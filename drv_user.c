/*
 * Copyright (C) 2012-2026 SefetOS by Dmitry H
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

//drv_user.c — менеджер драйверов для Ring 3 (ioctl-подобная система).
//
//Реестр именованных драйверов и три системных вызова:
//  SYS_DRV_OPEN(name)  -> хэндл (индекс в таблице открытых хэндлов)
//  SYS_DRV_IOCTL(h, op, uarg, size) -> диспетчеризация в drv_user_api_t->ioctl
//  SYS_DRV_CLOSE(h)
//
//Безопасность:
//  - ACL: SYS_DRV_OPEN разрешён только залогиненной задаче (uid != UID_NOBODY);
//    драйверы с DRV_ACL_SU (usb, block, ФС) — только суперпользователю;
//  - Владение:
//    Хэндл принадлежит открывшей задаче (drv_open_t.owner_pid),
//    ioctl/close по чужому хэндлу отвечают DRV_ERR_BADHANDLE;
//    при завершении задачи cleanup_tasks() вызывает drv_user_task_cleanup()
//  - uarg: Кроме диапазона [USER_VA_BASE, USER_STACK_VA_TOP) менеджер проверяет,
//    что каждый затрагиваемый 4К-байт реально замаплен в адресном пространстве
//    вызвавшей задачи (P=1 в PT).
//
//Драйвер может отдать Ring 3 свою расшаренную память (DRV_IOCTL_GET_SHARED):
//Менеджер отображает её в адресное пространство задачи в окне
//USER_MMAP_VA_BASE..USER_MMAP_VA_LIMIT, и программа дальше работает с ней напрямую
//Отобразить shared-память может только владелец хэндла;
//Страницы не попадают в vm_pages задачи (vm_pages_free_all при выходе их не трогает) -
//владелец памяти драйвер.

#include "include-kernel/drv_user.h"
#include "include-kernel/kernel_heap.h"
#include "include-kernel/task.h"
#include "include-kernel/vmm.h"
#include "include-kernel/lib.h"
#include "include-kernel/kconsole.h"
#include "include-kernel/comdebug.h"

#define DRV_REGISTRY_MAX 16
#define DRV_MMAP_MAX     32

//Окно отображения расшаренной памяти драйверов в адресном пространстве задач.
//Лежит между кучей Ring 3 (растет от 0x50000000) и user stack
//(USER_STACK_VA_FLOOR..USER_STACK_VA_TOP).
//До окна куча не дорастет, для этого нужно 256 MB heap, а всё количество RAM — ориентировочно, должно быть не меньше 128 MB,
//иначе совсем печально. Но, это еще обсуждаемо.
#define USER_MMAP_VA_BASE   0x60000000u
#define USER_MMAP_VA_LIMIT  0x70000000u

typedef struct
{
    char     name[24];
    uint8_t  type;                     //DESCR_*
    uint8_t  used;
    uint8_t  acl;                      //DRV_ACL_*: кто может открыть (SYS_DRV_OPEN)
    uint32_t opens;                    //число открытых хэндлов (диагностика)
    const drv_user_api_t *user_api;    //NULL — драйвер без Ring 3 интерфейса
} drv_entry_t;

typedef struct
{
    uint8_t  used;
    uint32_t phys;        //физический адрес блока
    uint32_t size;        //байт
    uint32_t flags;       //DRV_SHARED_*
    uint32_t va;          //VA в чужом адресном пространстве (для idempotency)
} drv_mmap_t;

//Открытый хэндл. Хэндл, который видит Ring 3 — индекс в этой таблице:
//Каждый open даёт отдельное владение, и чужой хэндл для другой задачи просто не существует.
typedef struct
{
    uint8_t  used;
    uint32_t drv;         //индекс в drv_registry
    uint32_t owner_pid;   //pid задачи-владельца
} drv_open_t;

#define DRV_OPENS_MAX 32

static drv_entry_t drv_registry[DRV_REGISTRY_MAX];
static uint32_t    drv_registry_count = 0;
static drv_open_t  drv_opens[DRV_OPENS_MAX];
static drv_mmap_t  drv_mmaps[DRV_MMAP_MAX];
static uint32_t    drv_mmap_next_va = USER_MMAP_VA_BASE;
static uint8_t     drv_user_ready = 0;

//Прототипы (определения — в конце файла, после ioctl)
static void drv_open_release(uint32_t i);
static int  drv_open_alloc(uint32_t drv_index, uint32_t owner_pid);

// Проверка пользовательского указателя:
//Должен лежать в диапазоне адресного пространства задач (код ELF 0x48000000, куча 0x50000000,
// окно mmap 0x60000000, стек ниже 0x80000000), и каждый затрагиваемый 4К-байт
//должен быть реально замаплен (P=1 в PT вызвавшей задачи).
//NULL/size==0 — валидная пара "нет аргумента".
static int drv_user_ptr_ok(uint32_t ptr, uint32_t size)
{
    if (ptr == 0) return (size == 0);
    if (ptr < USER_VA_BASE || ptr >= USER_STACK_VA_TOP) return 0;
    if (size && (USER_STACK_VA_TOP - ptr) < size) return 0;  //пересечение верхней границы/переполнение

    //Маппинг: Страница каждого края диапазона и все страницы между ними.
    //Физический адрес 0 пользовательские страницы не получают (нулевая страница
    //резервируется загрузчиком), поэтому 0 = "не замаплено".
    if (!current_task || !current_task->page_dir) return 0;
    uint32_t first = ptr & ~(PAGE_SIZE - 1);
    uint32_t last  = (ptr + (size ? size - 1 : 0)) & ~(PAGE_SIZE - 1);
    for (uint32_t page = first; ; page += PAGE_SIZE)
    {
        if (vmm_get_phys_addr(current_task->page_dir, page) == 0) return 0;
        if (page == last) break;
    }
    return 1;
}

//Открытая обертка проверки указателя для других op-протоколов (SYS_WM_IOCTL, SYS_PROC):
//Та же дисциплина, что внутри менеджера драйверов
int drv_user_check_ptr(uint32_t ptr, uint32_t size)
{
    return drv_user_ptr_ok(ptr, size);
}

void drv_user_init(void)
{
    memset(drv_registry, 0, sizeof(drv_registry));
    memset(drv_opens, 0, sizeof(drv_opens));
    memset(drv_mmaps, 0, sizeof(drv_mmaps));
    drv_registry_count = 0;
    drv_mmap_next_va = USER_MMAP_VA_BASE;
    drv_user_ready = 1;
}

int drv_user_count(void)
{
    return (int)drv_registry_count;
}


// Регистрация драйвера
int drv_user_register(const char *name, uint8_t type, uint8_t acl,
                      const drv_user_api_t *user_api)
{
    if (!drv_user_ready || !name || !name[0]) return DRV_ERR_BADARG;

    drv_entry_t *slot = 0;
    //повторная регистрация обновляет запись (драйвер может перечитать user_api)
    for (uint32_t i = 0; i < drv_registry_count; i++)
    {
        if (drv_registry[i].used && strcmp(drv_registry[i].name, name) == 0)
        {
            slot = &drv_registry[i];
            break;
        }
    }
    if (!slot)
    {
        if (drv_registry_count >= DRV_REGISTRY_MAX) return DRV_ERR_NOMEM;
        slot = &drv_registry[drv_registry_count++];
    }

    strncpy(slot->name, name, sizeof(slot->name) - 1);
    slot->name[sizeof(slot->name) - 1] = '\0';
    slot->type = type;
    slot->acl = (acl == DRV_ACL_SU) ? DRV_ACL_SU : DRV_ACL_USER;
    slot->user_api = user_api;
    slot->used = 1;
    return (int)(slot - drv_registry);
}

void drv_user_unregister(const char *name)
{
    if (!name) return;
    for (uint32_t i = 0; i < drv_registry_count; i++)
    {
        if (drv_registry[i].used && strcmp(drv_registry[i].name, name) == 0)
        {
            drv_registry[i].used = 0;
            return;
        }
    }
}


// Системный вызов SYS_DRV_OPEN:
//ebx = const char *name (Ring 3) -> eax = хэндл (>= 0) или DRV_ERR_*
//ACL: UID_NOBODY не пускаем никуда;
//DRV_ACL_SU — только суперпользователю.
//Единая точка входа: ioctl/close дальше привязаны к владельцу хэндла.
void systemcall_drv_open(struct regs *r)
{
    const char *uname = (const char *)r->ebx;

    //ACL: доступ к драйверам только после входа в систему
    if (!current_task || current_task->uid == UID_NOBODY)
    {
        r->eax = (uint32_t)DRV_ERR_PERM;
        return;
    }

    if (!drv_user_ptr_ok((uint32_t)uname, 0))
    {
        r->eax = (uint32_t)DRV_ERR_BADARG;
        return;
    }

    char kname[24];
    uint32_t i = 0;
    for (; i < sizeof(kname) - 1; i++)
    {
        //Строка может пересекать границу страниц — проверяем каждую новую
        //страницу, прежде чем читать из неё (иначе page fault в ядре)
        if ((((uint32_t)uname + i) & (PAGE_SIZE - 1)) == 0 &&
                !drv_user_ptr_ok((uint32_t)(uname + i), 1))
        {
            r->eax = (uint32_t)DRV_ERR_BADARG;
            return;
        }
        char c = uname[i];
        if (c == '\0') break;
        kname[i] = c;
    }
    kname[i] = '\0';
    if (kname[0] == '\0')
    {
        r->eax = (uint32_t)DRV_ERR_BADARG;
        return;
    }

    for (uint32_t j = 0; j < drv_registry_count; j++)
    {
        if (drv_registry[j].used && strcmp(drv_registry[j].name, kname) == 0)
        {
            //ACL: Суперпользовательские драйверы — только su
            if (drv_registry[j].acl == DRV_ACL_SU && !current_task->su)
            {
                r->eax = (uint32_t)DRV_ERR_PERM;
                return;
            }
            int h = drv_open_alloc(j, current_task->pid);
            if (h < 0)
            {
                r->eax = (uint32_t)DRV_ERR_NOMEM;
                return;
            }
            drv_registry[j].opens++;
            //com_puts("[DRV] open '");
            //com_puts(kname);
            //com_puts("'\n");
            r->eax = (uint32_t)h;
            return;
        }
    }
    //com_puts("[DRV] open '");
    //com_puts(kname);
    //com_puts("' -> not found\n");
    r->eax = (uint32_t)DRV_ERR_NOTFOUND;
}

// Системный вызов SYS_DRV_CLOSE: ebx = handle
//Хэндл закрывает только владелец
void systemcall_drv_close(struct regs *r)
{
    int h = (int)r->ebx;
    if (!current_task || h < 0 || h >= DRV_OPENS_MAX ||
            !drv_opens[h].used ||
            drv_opens[h].owner_pid != current_task->pid)
    {
        r->eax = (uint32_t)DRV_ERR_BADHANDLE;
        return;
    }
    drv_open_release((uint32_t)h);
    r->eax = 0;
}

// Системный вызов SYS_DRV_IOCTL:
//   ebx = handle, ecx = op, edx = void *uarg (Ring 3), esi = uarg_size
// -> eax = результат драйвера/менеджера или DRV_ERR_*
//Хэндл валиден только у владельца:
//ioctl по чужому хэндлу — DRV_ERR_BADHANDLE.
void systemcall_drv_ioctl(struct regs *r)
{
    int      h    = (int)r->ebx;
    uint32_t op   = r->ecx;
    void    *uarg = (void *)r->edx;
    uint32_t size = r->esi;

    if (!current_task || h < 0 || h >= DRV_OPENS_MAX || !drv_opens[h].used ||
            drv_opens[h].owner_pid != current_task->pid)
    {
        r->eax = (uint32_t)DRV_ERR_BADHANDLE;
        return;
    }

    uint32_t d = drv_opens[h].drv;
    if (d >= drv_registry_count || !drv_registry[d].used)
    {
        r->eax = (uint32_t)DRV_ERR_BADHANDLE;
        return;
    }
    if (!drv_user_ptr_ok((uint32_t)uarg, size))
    {
        r->eax = (uint32_t)DRV_ERR_BADARG;
        return;
    }

    drv_entry_t *e = &drv_registry[d];

    //Карточка драйвера — общая для всех, реализует сам менеджер
    if (op == DRV_IOCTL_GET_INFO)
    {
        if (!uarg || size < sizeof(drv_info_t))
        {
            r->eax = (uint32_t)DRV_ERR_BADARG;
            return;
        }
        drv_info_t *ui = (drv_info_t *)uarg;
        //com_puts("[DRV] GET_INFO\n");
        ui->abi_version = DRV_USER_ABI_VERSION;
        strncpy(ui->name, e->name, sizeof(ui->name) - 1);
        ui->name[sizeof(ui->name) - 1] = '\0';
        ui->longname[0] = '\0';
        ui->type = e->type;
        ui->flags = e->user_api ? e->user_api->flags : 0;
        r->eax = 0;
        return;
    }

    if (!e->user_api)
    {
        r->eax = (uint32_t)DRV_ERR_NOIF;
        return;
    }

    //Отображение shared-памяти:
    //Драйвер возвращает phys/size/flags, маппинг в задачу делает менеджер (драйверы не трогают чужие CR3)
    if (op == DRV_IOCTL_GET_SHARED)
    {
        if (!(e->user_api->flags & DRV_UF_MMAP) || !e->user_api->ioctl)
        {
            //com_puts("[DRV] GET_SHARED: no MMAP cap\n");
            r->eax = (uint32_t)DRV_ERR_UNSUPPORTED;
            return;
        }
        if (!uarg || size < sizeof(drv_shared_map_t))
        {
            //com_puts("[DRV] GET_SHARED: bad arg size=");
            //com_puthex(size);
            //com_puts("\n");
            r->eax = (uint32_t)DRV_ERR_BADARG;
            return;
        }
        int rc = e->user_api->ioctl(e->user_api->user_priv, op, uarg, size);
        if (rc != 0)
        {
            //com_puts("[DRV] GET_SHARED: drv rc=");
            //com_puthex((uint32_t)rc);
            //com_puts("\n");
            r->eax = (uint32_t)rc;
            return;
        }

        drv_shared_map_t *um = (drv_shared_map_t *)uarg;
        uint32_t phys  = um->phys;
        uint32_t size2 = um->size;
        uint32_t flags = um->flags;

        if (size2 == 0 || (size2 & (PAGE_SIZE - 1)) != 0 ||
                size2 > USER_MMAP_VA_LIMIT - USER_MMAP_VA_BASE ||
                phys < 0x1000 || (phys & (PAGE_SIZE - 1)) != 0 ||
                phys >= 0xC0000000 || phys + size2 > 0xC0000000)
        {
            //com_puts("[DRV] GET_SHARED: bad block phys=");
            //com_puthex(phys);
            //com_puts(" size=");
            //com_puthex(size2);
            //com_puts("\n");
            r->eax = (uint32_t)DRV_ERR_BADARG;
            return;
        }

        uint32_t pages = size2 / PAGE_SIZE;

        //Если память уже выделена и та же, выходим
        for (uint32_t i = 0; i < DRV_MMAP_MAX; i++)
        {
            if (!drv_mmaps[i].used || drv_mmaps[i].phys != phys ||
                    drv_mmaps[i].size != size2) continue;
            if (vmm_get_phys_addr(current_task->page_dir, drv_mmaps[i].va) == phys)
            {
                um->user_va = (void *)drv_mmaps[i].va;
                r->eax = 0;
                return;
            }
        }

        //Поиск окна - сначала продвигаемся по bump-указателю, при его исчерпании — переиспользуем окна мертвых задач
        uint32_t va = 0;
        if (drv_mmap_next_va + size2 <= USER_MMAP_VA_LIMIT)
        {
            va = drv_mmap_next_va;
            drv_mmap_next_va += size2;
        }
        else
        {
            for (uint32_t i = 0; i < DRV_MMAP_MAX; i++)
            {
                if (drv_mmaps[i].used &&
                        vmm_get_phys_addr(current_task->page_dir, drv_mmaps[i].va) != drv_mmaps[i].phys)
                {
                    //окно задачи, которая уже умерла — занимаем его заново
                    if (drv_mmaps[i].size >= size2)
                    {
                        va = drv_mmaps[i].va;
                        drv_mmaps[i].used = 0;
                        break;
                    }
                }
            }
            if (!va)
            {
                //com_puts("[DRV] GET_SHARED: VA window exhausted\n");
                r->eax = (uint32_t)DRV_ERR_NOMEM;
                return;
            }
        }

        uint32_t pte_flags = PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
        if (flags & DRV_SHARED_UC) pte_flags |= PAGE_PWT | PAGE_PCD;

        for (uint32_t i = 0; i < pages; i++)
        {
            vmm_map_page(current_task->page_dir, va + i * PAGE_SIZE,
                         phys + i * PAGE_SIZE, pte_flags);
        }
        //Сброс TLB (мы в CR3 этой задачи)
        uint32_t flush_cr3;
        __asm__ __volatile__("mov %%cr3, %0\n\t" "mov %0, %%cr3"
                             : "=r"(flush_cr3) :: "memory");

        for (uint32_t i = 0; i < DRV_MMAP_MAX; i++)
        {
            if (!drv_mmaps[i].used)
            {
                drv_mmaps[i].used = 1;
                drv_mmaps[i].phys = phys;
                drv_mmaps[i].size = size2;
                drv_mmaps[i].flags = flags;
                drv_mmaps[i].va   = va;
                break;
            }
        }

        um->user_va = (void *)va;
        //com_puts("[DRV] GET_SHARED ok: phys=");
        //com_puthex(phys);
        //com_puts(" va=");
        //com_puthex(va);
        //com_puts(" pages=");
        //com_puthex(pages);
        //com_puts("\n");
        r->eax = 0;
        return;
    }

    //Обычные op-коды — драйверу
    if (!e->user_api->ioctl)
    {
        r->eax = (uint32_t)DRV_ERR_NOIF;
        return;
    }
    r->eax = (uint32_t)e->user_api->ioctl(e->user_api->user_priv, op, uarg, size);
}

// Освободить слот открытого хэндла (общий для close и task_cleanup)
static void drv_open_release(uint32_t i)
{
    if (!drv_opens[i].used) return;
    uint32_t d = drv_opens[i].drv;
    drv_opens[i].used = 0;
    if (d < drv_registry_count && drv_registry[d].opens > 0)
        drv_registry[d].opens--;
}

// Закрыть все хэндлы умершей задачи (вызывается из cleanup_tasks, task.c).
//Без этого слоты протекают: таблица конечна (DRV_OPENS_MAX), а хэндл
//мертвой задачи не может быть закрыт ни одним живым процессом.
void drv_user_task_cleanup(uint32_t pid)
{
    if (!drv_user_ready || pid == 0) return;  //pid 0 — у ядра/idle
    for (uint32_t i = 0; i < DRV_OPENS_MAX; i++)
    {
        if (drv_opens[i].used && drv_opens[i].owner_pid == pid)
            drv_open_release(i);
    }
}

// Поиск свободного слота открытых хэндлов
static int drv_open_alloc(uint32_t drv_index, uint32_t owner_pid)
{
    for (uint32_t i = 0; i < DRV_OPENS_MAX; i++)
    {
        if (!drv_opens[i].used)
        {
            drv_opens[i].used = 1;
            drv_opens[i].drv = drv_index;
            drv_opens[i].owner_pid = owner_pid;
            return (int)i;
        }
    }
    return DRV_ERR_NOMEM;   //все слоты заняты
}

// Таймерный опрос драйверов из IRQ0.
// Вызывается только при kernel_schedule_lock == 0;
void drv_timer_poll(void)
{
    if (!drv_user_ready) return;
    for (uint32_t j = 0; j < drv_registry_count; j++)
    {
        const drv_entry_t *e = &drv_registry[j];
        if (e->used && e->user_api && e->user_api->timer_poll)
            e->user_api->timer_poll(e->user_api->user_priv);
    }
}
