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

//wm_user.c - функции Ring 3 оконной подсистемы.
//Принцип работы: "ядро - механизм, WM - логика и композинг".


#include "include-kernel/wm_user.h"
#include <stdint.h>
#include <stddef.h>
#include "include-kernel/kernel.h"
#include "include-kernel/task.h"
#include "include-kernel/kconsole.h"
#include "include-kernel/kernel_heap.h"
#include "include-kernel/lib.h"
#include "include-kernel/pmm.h"
#include "include-kernel/drv_user.h"
#include "include-kernel/comdebug.h"
#include "include-kernel/graphic_layer.h"
#include "userspace/include/syscall.h"
#include "userspace/include/wm_ioctl_op.h"

//=== Реестр оконного менеджера ===
//WM в системе один:
//Cлот tty 0 - его собственный терминал (он - лидер сессии, порожден kernel_init_thread после логина),
//слоты 1..N-1 - его окна

typedef struct
{
    bool     registered;
    uint32_t owner_pid;     //pid задачи-WM (все операции кроме REGISTER - только ей)
    uint32_t owner_tty;     //tty WM (0): В его кольцо попадают глобальные хоткеи
    uint32_t owner_uid;     //креды на момент регистрации (диагностика)
    uint32_t owner_gid;
    uint32_t owner_su;
} wm_registry_t;

static wm_registry_t wm_reg;

//Таблица глобальных хоткеев: packed-события (scancode | type<<8).
//Совпавшее событие ядро кладет в кольцо tty WM, остальные - в tty фокуса
static uint32_t wm_hotkeys[WM_HOTKEY_MAX];
static uint32_t wm_hotkey_count = 0;

//=== GUI-слоты: Канал канвасов "клиент -> WM" ===
//Клиент рисует окно в свой канвас и выкладывает его в ядерный буфер слота
//(WIN_PUT), WM забирает пиксели (WIN_GET) и композирует.
//Буфер - в native формате экрана, поэтому WM копирует строки без перекодировки.
//События (мышь в координатах контента, фокус) WM кладет в кольцо слота.
//
//У слота два режима хранения контента.
//legacy - буфер в kernel heap (фолбэк, полный syscall-путь).
//shared - физические страницы (заголовок wm_gui_shdr_t + канвас), замапленные
//         в каталоги клиента и WM в одно и то же окно VA.
//         Пиксели и bbox клиент кладет сам (utty_win_put), WM читает напрямую, события
//         ходят через ринг заголовка. Ядро остается механизмом:
//         Выделить, отобразить, освободить. Syscall-операции PUT/GET/PUSH/GET_EVENTS
//         обслуживают ядерный буфер через отображение
//         текущей задачи (клиент видит окно слота в своем каталоге, WM - в своем, VA один и тот же).
typedef struct
{
    bool     used;
    bool     shared;           //канвас в разделяемой памяти (frames+ctl), pix == NULL
    uint32_t owner_pid;
    uint32_t owner_tty;            //tty клиента (для маршрутизации фокуса клавиатуры)
    uint32_t w, h;                 //размер контента в пикселях
    uint32_t cpp;                  //байт на пиксель (native формат экрана)
    uint8_t *pix;                  //legacy: Буфер w*h*cpp (kernel heap). shared: NULL
    uint32_t dirty_generation;     //растет при каждом изменении канваса (зеркало ядра)
    bool     dirty_any;
    uint32_t bbox_x0, bbox_y0, bbox_x1, bbox_y1;   //включительно
    char     title[32];
    uint32_t ev[WM_GUI_EV_RING];   //legacy: Кольцо событий окна, shared: Кольцо в заголовке
    uint32_t ev_head, ev_tail;     //head - позиция записи, tail - чтения
    //=== Разделяемый канвас ===
    uint32_t ctl_phys;                     //физическая страница заголовка
    uint32_t nframes;                      //страниц канваса
    uint32_t frames[WM_GUI_MAX_FRAMES];    //физические страницы канваса
    uint32_t npark;                        //парковка кадров после ресайза
    uint32_t park[WM_GUI_MAX_FRAMES];      //(устаревшие переводы TLB клиентов)
} wm_gui_win_t;

static wm_gui_win_t wm_gui_wins[WM_GUI_MAX];

//=== Прямой LFB WM ===
//Видеопамять текущего режима отображается в каталог WM (WM_FB_VA_BASE):
//WM композитит в LFB сам, ядро перестает копировать пиксели
//SYS_FB_BLIT'ом на каждый кадр.
//Страницы не выделяются (device memory) - учитывается только число замапленных PTE для
//снятия при UNREGISTER.
//При смерти WM каталог задачи уничтожается вместе с ним,
//новому WM REGISTER обнуляет счетчик
static uint32_t wm_fb_pages = 0;   //страниц, замапленных на WM_FB_VA_BASE у WM

//Поиск задачи по pid (определение ниже, нужно разделяемой механике)
static task_t *wm_find_task(uint32_t pid);

//=== Отложенное освобождение разделяемых страниц ===
//TLB другой задачи может держать устаревший перевод снятой страницы до ближайшей смены CR3.
//Страницы закрывшихся слотов лежат здесь до следующего WIN_OPEN - к тому
//моменту каждая задача прошла через смену CR3, и переиспользование безопасно
static uint32_t wm_gui_grave[512];
static uint32_t wm_gui_grave_n = 0;

static void wm_gui_grave_push(uint32_t phys)
{
    if (phys == 0) return;
    if (wm_gui_grave_n < sizeof(wm_gui_grave) / sizeof(wm_gui_grave[0]))
    {
        wm_gui_grave[wm_gui_grave_n++] = phys;
    }
    else
    {
        pmm_free_page((void *)phys);   //переполнение - риск принимаем
    }
}

static void wm_gui_grave_flush(void)
{
    for (uint32_t i = 0; i < wm_gui_grave_n; i++)
    {
        pmm_free_page((void *)wm_gui_grave[i]);
    }
    wm_gui_grave_n = 0;
}

//=== VA разделяемого слота ===
//База окна слота в Ring 3 - одна и та же для клиента и WM (каждый мапит ее
//в своем каталоге). Ядро обращается к ней только когда текущая задача -
//владелец или WM (иначе окно слота в активном CR3 отсутствует)

//База окна слота (idx - 0..WM_GUI_MAX-1)
static uint32_t wm_gui_sh_base(uint32_t idx)
{
    return WM_GUI_SH_VA_BASE + idx * WM_GUI_SH_SLOT_STEP;
}

//Заголовок слота в активном адресном пространстве
static wm_gui_shdr_t *wm_gui_shdr(uint32_t idx)
{
    return (wm_gui_shdr_t *)wm_gui_sh_base(idx);
}

//Замаплено ли окно слота в каталог текущей задачи.
//Ядро обращается к заголовку/канвасу через VA слота активного CR3
static bool wm_gui_sh_mapped(uint32_t idx)
{
    if (!current_task) return false;
    return vmm_get_phys_addr(current_task->page_dir, wm_gui_sh_base(idx)) != 0;
}

//Канвас слота в активном адресном пространстве
static uint8_t *wm_gui_sh_canvas(uint32_t idx)
{
    return (uint8_t *)(wm_gui_sh_base(idx) + WM_GUI_SH_CANVAS_OFF);
}

//Формат экрана: cpp активного режима (0 - графика недоступна)
static uint32_t wm_gui_fb_mode(gr_mode_info_t *out)
{
    if (gr_get_current_mode(out) == GR_OK &&
            out->xres != 0 && out->yres != 0 &&
            out->bpp != 0 && (out->bpp == 16 || out->bpp == 24 || out->bpp == 32))
    {
        return out->bpp / 8;
    }
    return 0;
}

//Освободить слот.
//legacy: pix в kernel heap, kfree со спинлоком - безопасно из cleanup_tasks.
//shared: Страницы заголовка/канваса/парковки - в буфер отложенного освобождения.
//Отображения владельца и WM не снимаются
static void wm_gui_reset(uint32_t idx)
{
    wm_gui_win_t *g = &wm_gui_wins[idx];
    if (g->shared)
    {
        //Заголовок гасим - но только через активное адресное пространство (CR3).
        //wm_gui_sh_mapped проверяет каталог current_task, но совпадать с активным
        //CR3 он обязан лишь в syscall-контексте (WIN_CLOSE владельца/WM).
        //cleanup_tasks переключает CR3 на kernel_directory еще до вызова
        //wm_user_on_task_death -> wm_gui_cleanup_pid -> wm_gui_reset:
        //Окно слотов (user-VA WM_GUI_SH_VA_BASE, PDE 256..511) в kernel_directory
        //не замаплено - identity-маппинг ядра достает только до границы RAM.
        uint32_t active_cr3 = 0;
        __asm__ __volatile__("mov %%cr3, %0" : "=r"(active_cr3) : : "memory");
        if (current_task &&
                (current_task->pid == g->owner_pid ||
                 current_task->pid == wm_reg.owner_pid))
        {
            if ((active_cr3 & 0xFFFFF000) ==
                    (current_task->page_dir_phys & 0xFFFFF000) &&
                    wm_gui_sh_mapped(idx))
            {
                //Syscall-контекст (WIN_CLOSE владельца или WM):
                //окно слота замаплено в активном каталоге - гасим через VA слота
                wm_gui_shdr_t *sh = wm_gui_shdr(idx);
                if (sh->magic == WM_GUI_SH_MAGIC) sh->magic = 0;
            }
            else if (g->ctl_phys != 0 &&
                     (active_cr3 & 0xFFFFF000) ==
                     ((uint32_t)kernel_directory & 0xFFFFF000) &&
                     vmm_get_phys_addr(kernel_directory, g->ctl_phys) ==
                     (g->ctl_phys & 0xFFFFF000))
            {
                //cleanup_tasks: Активен kernel_directory.
                //VA слота в нем нет - заголовок гасим через identity-окно (VA == PA):
                //Страница - RAM из PMM, а kernel_directory identity-мапит всю RAM.
                //Зависшие потребители (chorus проверяет magic заголовка) увидят
                //смерть слота
                volatile uint32_t *sh_magic =
                    (volatile uint32_t *)(uintptr_t)g->ctl_phys;
                if (*sh_magic == (uint32_t)WM_GUI_SH_MAGIC) *sh_magic = 0;
            }
        }
        //Контент - в буфер отложенного освобождения (заголовок, канвас, парковка ресайза)
        wm_gui_grave_push(g->ctl_phys);
        for (uint32_t i = 0; i < g->nframes; i++) wm_gui_grave_push(g->frames[i]);
        for (uint32_t i = 0; i < g->npark; i++) wm_gui_grave_push(g->park[i]);
    }
    else if (g->pix)
    {
        kfree(g->pix);
        g->pix = NULL;
    }
    memset(g, 0, sizeof(*g));
    //Снимок множества слотов изменился (WM_OP_STATE_MAP)
    wm_state_sh_publish();
}

//Смерть владельца: Его GUI-слоты закрываются, WM узнает через WIN_QUERY (state = 0)
static void wm_gui_cleanup_pid(uint32_t pid)
{
    for (uint32_t i = 0; i < WM_GUI_MAX; i++)
    {
        if (wm_gui_wins[i].used && wm_gui_wins[i].owner_pid == pid)
        {
            com_puts("[WM] gui slot closed (owner died), id=");
            com_puthex(i + 1);
            com_puts("\n");
            wm_gui_reset(i);
        }
    }
}

//Отметить регион контента измененным (bbox объединяется, версия растет)
static void wm_gui_mark(wm_gui_win_t *g, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (x >= g->w || y >= g->h) return;
    if (x + w > g->w) w = g->w - x;
    if (y + h > g->h) h = g->h - y;
    if (w == 0 || h == 0) return;

    uint32_t x1 = x + w - 1;
    uint32_t y1 = y + h - 1;
    if (!g->dirty_any)
    {
        g->bbox_x0 = x;
        g->bbox_y0 = y;
        g->bbox_x1 = x1;
        g->bbox_y1 = y1;
        g->dirty_any = true;
    }
    else
    {
        if (x < g->bbox_x0) g->bbox_x0 = x;
        if (y < g->bbox_y0) g->bbox_y0 = y;
        if (x1 > g->bbox_x1) g->bbox_x1 = x1;
        if (y1 > g->bbox_y1) g->bbox_y1 = y1;
    }
    g->dirty_generation++;
}

//Залить буфер слота цветом клиентской области PANEL (0xC6C6C6, как у ugui-окон) в нативном формате экрана.
static void wm_gui_fill_face(uint8_t *buf, uint32_t w, uint32_t h, uint32_t cpp)
{
    uint8_t pat[4];
    if (cpp == 2)
    {
        //RGB565 LE
        uint16_t v = (uint16_t)(((0xC6u >> 3) << 11) | ((0xC6u >> 2) << 5) |
                                (0xC6u >> 3));
        pat[0] = (uint8_t)(v & 0xFF);
        pat[1] = (uint8_t)(v >> 8);
    }
    else
    {
        //B,G,R[,A]
        pat[0] = 0xC6;
        pat[1] = 0xC6;
        pat[2] = 0xC6;
        pat[3] = 0xFF;
    }
    //Первая строка по пикселям, остальные - репликацией строки
    for (uint32_t x = 0; x < w; x++)
    {
        memcpy(buf + (size_t)x * cpp, pat, cpp);
    }
    for (uint32_t rr = 1; rr < h; rr++)
    {
        memcpy(buf + (size_t)rr * w * cpp, buf, (size_t)w * cpp);
    }
}

//Кольцо событий: Та же дисциплина cli, что у wm_push_event
//(PUT кладет WM из syscall-контекста, GET читает клиент)
static uint32_t wm_gui_ev_push(wm_gui_win_t *g, const uint32_t *events, uint32_t count)
{
    uint32_t efl;
    __asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(efl) : : "memory");
    uint32_t pushed = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t next = (g->ev_head + 1) % WM_GUI_EV_RING;
        if (next == g->ev_tail) break;   //Кольцо полное - лишнее отбрасывается
        g->ev[g->ev_head] = events[i];
        g->ev_head = next;
        pushed++;
    }
    __asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(efl) : "memory");
    return pushed;
}

static uint32_t wm_gui_ev_pop(wm_gui_win_t *g, uint32_t *out, uint32_t max)
{
    uint32_t efl;
    __asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(efl) : : "memory");
    uint32_t n = 0;
    while (n < max && g->ev_tail != g->ev_head)
    {
        out[n++] = g->ev[g->ev_tail];
        g->ev_tail = (g->ev_tail + 1) % WM_GUI_EV_RING;
    }
    __asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(efl) : "memory");
    return n;
}

//GUI-слот по id (1..WM_GUI_MAX) или NULL
static wm_gui_win_t *wm_gui_by_id(uint32_t win_id)
{
    if (win_id == 0 || win_id > WM_GUI_MAX) return NULL;
    wm_gui_win_t *g = &wm_gui_wins[win_id - 1];
    return g->used ? g : NULL;
}

//Проверка региона контента (WIN_PUT/WIN_GET)
static bool wm_gui_rect_ok(const wm_gui_win_t *g, const wm_win_pix_arg_t *a)
{
    if (a->w == 0 || a->h == 0) return false;
    if (a->x >= g->w || a->y >= g->h) return false;
    if (a->x + a->w > g->w || a->y + a->h > g->h) return false;
    if (a->pitch < a->w * g->cpp) return false;   //строки региона обязаны помещаться
    return true;
}

//=== Разделяемый канвас: Механика ===

//Замапить диапазон физических страниц в каталог задачи.
//false - не хватило физической страницы под таблицу (частично замапленный
//диапазон откатывает вызывающий)
static bool wm_gui_map_range(page_directory_t *dir, uint32_t va,
                             const uint32_t *phys, uint32_t count)
{
    uint32_t flags = PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    for (uint32_t i = 0; i < count; i++)
    {
        vmm_map_page(dir, va + i * PAGE_SIZE, phys[i], flags);
        if (vmm_get_phys_addr(dir, va + i * PAGE_SIZE) != (phys[i] & 0xFFFFF000))
        {
            return false;
        }
    }
    return true;
}

//Снять отображение диапазона
static void wm_gui_unmap_range(page_directory_t *dir, uint32_t va, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        vmm_unmap_page(dir, va + i * PAGE_SIZE);
    }
}

//Отметить регион измененным в заголовке разделяемого слота (и в зеркале ядра).
//Зовется, когда текущая задача - владелец или WM (определяется правами операции).
//Порядок seqlock: Пиксели (записал вызвавший) -> bbox -> версия
static void wm_gui_sh_mark(wm_gui_win_t *g, uint32_t idx,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    wm_gui_mark(g, x, y, w, h);   //зеркало ядра
    wm_gui_shdr_t *sh = wm_gui_shdr(idx);
    sh->bbox_x = g->bbox_x0;
    sh->bbox_y = g->bbox_y0;
    sh->bbox_w = g->bbox_x1 - g->bbox_x0 + 1;
    sh->bbox_h = g->bbox_y1 - g->bbox_y0 + 1;
    sh->dirty_generation = g->dirty_generation;
}

//Кольцо событий заголовка: Запись (сторона WM - сама или через ядро)
static uint32_t wm_gui_sh_ev_push(uint32_t idx, const uint32_t *events, uint32_t count)
{
    wm_gui_shdr_t *sh = wm_gui_shdr(idx);
    uint32_t pushed = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t next = (sh->ev_head + 1) % WM_GUI_EV_RING;
        if (next == sh->ev_tail) break;   //Кольцо полное - лишнее отбрасывается
        sh->ev[sh->ev_head] = events[i];
        sh->ev_head = next;
        pushed++;
    }
    return pushed;
}

//Кольцо событий заголовка: чтение (сторона клиента)
static uint32_t wm_gui_sh_ev_pop(uint32_t idx, uint32_t *out, uint32_t max)
{
    wm_gui_shdr_t *sh = wm_gui_shdr(idx);
    uint32_t n = 0;
    while (n < max && sh->ev_tail != sh->ev_head)
    {
        out[n++] = sh->ev[sh->ev_tail];
        sh->ev_tail = (sh->ev_tail + 1) % WM_GUI_EV_RING;
    }
    return n;
}

//Освежить зеркало ядра живыми значениями заголовка (seqlock-чтение bbox).
//Зовется из WIN_QUERY, когда текущая задача - владелец или WM.
//Возвращает 0, если заголовок не выглядит живой (magic/геометрия чужие)
static bool wm_gui_sh_refresh(wm_gui_win_t *g, uint32_t idx)
{
    wm_gui_shdr_t *sh = wm_gui_shdr(idx);
    if (sh->magic != WM_GUI_SH_MAGIC) return false;
    if (sh->cpp != g->cpp || sh->w != g->w || sh->h != g->h) return false;

    uint32_t gen1 = sh->dirty_generation;
    uint32_t bx = sh->bbox_x, by = sh->bbox_y;
    uint32_t bw = sh->bbox_w, bh = sh->bbox_h;
    uint32_t gen2 = sh->dirty_generation;
    if (gen1 != gen2)
    {
        //Заголовок меняется на ходу: целостный bbox неизвестен - берем весь контент
        bx = 0;
        by = 0;
        bw = g->w;
        bh = g->h;
        gen2 = gen1;
    }
    g->dirty_generation = gen2;
    if (bw != 0 && bh != 0)
    {
        g->bbox_x0 = bx;
        g->bbox_y0 = by;
        g->bbox_x1 = bx + bw - 1;
        g->bbox_y1 = by + bh - 1;
        g->dirty_any = true;
    }
    else
    {
        g->dirty_any = false;
    }
    return true;
}

//Открыть слот с разделяемым канвасом. Физические страницы заголовка и канваса
//мапятся в каталог клиента (текущая задача) и каталог WM.
//0 = успех,
//-1 = отказ (слот остается чистым, вызыващий уходит в legacy)
static int wm_gui_open_shared(wm_gui_win_t *g, uint32_t idx, uint32_t w, uint32_t h)
{
    uint32_t bytes = w * h * g->cpp;
    uint32_t nframes = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;

    uint32_t ctl_phys = (uint32_t)pmm_alloc_page();
    if (!ctl_phys) return -1;
    for (uint32_t i = 0; i < nframes; i++)
    {
        g->frames[i] = (uint32_t)pmm_alloc_page();
        if (!g->frames[i])
        {
            for (uint32_t j = 0; j < i; j++) pmm_free_page((void *)g->frames[j]);
            pmm_free_page((void *)ctl_phys);
            return -1;
        }
    }

    task_t *wm_task = wm_find_task(wm_reg.owner_pid);
    if (!wm_task)
    {
        for (uint32_t i = 0; i < nframes; i++) pmm_free_page((void *)g->frames[i]);
        pmm_free_page((void *)ctl_phys);
        return -1;
    }

    uint32_t flags = PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    uint32_t base = wm_gui_sh_base(idx);
    bool ok = true;
    //Клиент (текущая задача): Заголовок + канвас
    vmm_map_page(current_task->page_dir, base, ctl_phys, flags);
    if (vmm_get_phys_addr(current_task->page_dir, base) != (ctl_phys & 0xFFFFF000))
    {
        ok = false;
    }
    if (ok && !wm_gui_map_range(current_task->page_dir,
                                base + WM_GUI_SH_CANVAS_OFF, g->frames, nframes))
    {
        ok = false;
    }
    //WM: тот же заголовок и тот же канвас в его каталоге
    if (ok)
    {
        vmm_map_page(wm_task->page_dir, base, ctl_phys, flags);
        if (vmm_get_phys_addr(wm_task->page_dir, base) != (ctl_phys & 0xFFFFF000))
        {
            ok = false;
        }
    }
    if (ok && !wm_gui_map_range(wm_task->page_dir,
                                base + WM_GUI_SH_CANVAS_OFF, g->frames, nframes))
    {
        ok = false;
    }
    if (!ok)
    {
        //Откат: Снять что замапилось у обеих сторон, вернуть страницы в PMM
        wm_gui_unmap_range(current_task->page_dir, base + WM_GUI_SH_CANVAS_OFF, nframes);
        vmm_unmap_page(current_task->page_dir, base);
        wm_gui_unmap_range(wm_task->page_dir, base + WM_GUI_SH_CANVAS_OFF, nframes);
        vmm_unmap_page(wm_task->page_dir, base);
        for (uint32_t i = 0; i < nframes; i++) pmm_free_page((void *)g->frames[i]);
        pmm_free_page((void *)ctl_phys);
        return -1;
    }

    g->shared   = true;
    g->ctl_phys = ctl_phys;
    g->nframes  = nframes;
    g->npark    = 0;
    g->pix      = NULL;

    //Заголовок и клиентская область канваса - через отображение клиента (он текущая задача).
    //bbox = весь контент,
    //версия = 1: WM заберет канвас при первом проходе
    wm_gui_shdr_t *sh = wm_gui_shdr(idx);
    memset(sh, 0, sizeof(*sh));
    sh->magic = WM_GUI_SH_MAGIC;
    sh->w   = w;
    sh->h   = h;
    sh->cpp = g->cpp;
    sh->dirty_generation = 1;
    sh->bbox_x = 0;
    sh->bbox_y = 0;
    sh->bbox_w = w;
    sh->bbox_h = h;
    wm_gui_fill_face(wm_gui_sh_canvas(idx), w, h, g->cpp);
    return 0;
}

//Ресайз разделяемого слота (зывается только WM - WM в активном CR3).
//Новые кадры мапятся в буфер ресайза (TEMP_OFF), туда переносятся клиентская область и
//пересечение старого контента, затем PTE канваса у WM и клиента
//переворачиваются на новые кадры (без окна "нет страницы":
//Каждый PTE атомарно переходит старый кадр -> новый).
//Старые кадры - в парковку (TLB клиента может держать старые переводы до ближайшей смены CR3),
//из парковки - в буфер отложенного освобождения при закрытии слота или следующем ресайзе
static int wm_gui_resize_shared(wm_gui_win_t *g, uint32_t idx, uint32_t w, uint32_t h)
{
    uint32_t bytes = w * h * g->cpp;
    uint32_t nnew = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;

    uint32_t *nf = (uint32_t *)kmalloc(nnew * sizeof(uint32_t));
    if (!nf) return WM_ERR_NOMEM;
    for (uint32_t i = 0; i < nnew; i++)
    {
        nf[i] = (uint32_t)pmm_alloc_page();
        if (!nf[i])
        {
            for (uint32_t j = 0; j < i; j++) pmm_free_page((void *)nf[j]);
            kfree(nf);
            return WM_ERR_NOMEM;
        }
    }

    uint32_t flags = PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    uint32_t canvas = wm_gui_sh_base(idx) + WM_GUI_SH_CANVAS_OFF;
    uint32_t tmp = wm_gui_sh_base(idx) + WM_GUI_SH_TEMP_OFF;
    page_directory_t *dir = current_task->page_dir;   //WM - текущая задача

    //1) Буфер ресайза: Клиентская область + пересечение старого контента (активный CR3)
    if (!wm_gui_map_range(dir, tmp, nf, nnew))
    {
        wm_gui_unmap_range(dir, tmp, nnew);
        for (uint32_t i = 0; i < nnew; i++) pmm_free_page((void *)nf[i]);
        kfree(nf);
        return WM_ERR_NOMEM;
    }
    wm_gui_fill_face((uint8_t *)tmp, w, h, g->cpp);
    uint32_t cw = (w < g->w) ? w : g->w;
    uint32_t ch = (h < g->h) ? h : g->h;
    const uint8_t *oldc = wm_gui_sh_canvas(idx);
    for (uint32_t rr = 0; rr < ch; rr++)
    {
        memcpy((uint8_t *)tmp + (size_t)rr * w * g->cpp,
               oldc + (size_t)rr * g->w * g->cpp,
               (size_t)cw * g->cpp);
    }

    //2) Переворот PTE канваса у WM (активный CR3 - invlpg внутри vmm_map_page):
    //Лишние старые PTE (сжатие) снимаются
    for (uint32_t i = 0; i < nnew; i++)
    {
        vmm_map_page(dir, canvas + i * PAGE_SIZE, nf[i], flags);
    }
    if (g->nframes > nnew)
    {
        wm_gui_unmap_range(dir, canvas + nnew * PAGE_SIZE, g->nframes - nnew);
    }
    //3) Буфер ресайза чистим
    wm_gui_unmap_range(dir, tmp, nnew);

    //4) Клиент (неактивный каталог): Старый диапазон -> новые кадры.
    //TLB клиента может держать старые переводы до ближайшей смены CR3 - внутри
    //этого кванта его запись уходит в старый (паркованный) кадр и просто
    //теряется, дальше переводы свежие, порчи памяти нет
    task_t *own = wm_find_task(g->owner_pid);
    if (own)
    {
        if (g->nframes > nnew)
        {
            wm_gui_unmap_range(own->page_dir, canvas + nnew * PAGE_SIZE,
                               g->nframes - nnew);
        }
        for (uint32_t i = 0; i < nnew; i++)
        {
            vmm_map_page(own->page_dir, canvas + i * PAGE_SIZE, nf[i], flags);
        }
    }

    //5) Старые кадры - в парковку, прежняя парковка - в буфер отложенного освобождения
    for (uint32_t i = 0; i < g->npark; i++) wm_gui_grave_push(g->park[i]);
    memcpy(g->park, g->frames, g->nframes * sizeof(uint32_t));
    g->npark = g->nframes;
    memcpy(g->frames, nf, nnew * sizeof(uint32_t));
    g->nframes = nnew;
    kfree(nf);

    //6) Метаданные: Ядро и заголовок.
    //Порядок seqlock: Геометрия, bbox, версия
    g->w = w;
    g->h = h;
    g->bbox_x0 = 0;
    g->bbox_y0 = 0;
    g->bbox_x1 = w - 1;
    g->bbox_y1 = h - 1;
    g->dirty_any = true;
    g->dirty_generation++;
    wm_gui_shdr_t *sh = wm_gui_shdr(idx);
    sh->w   = w;
    sh->h   = h;
    sh->bbox_x = 0;
    sh->bbox_y = 0;
    sh->bbox_w = w;
    sh->bbox_h = h;
    sh->dirty_generation = g->dirty_generation;
    //Геометрия слота изменилась - обновляем снимок (WM_OP_STATE_MAP)
    wm_state_sh_publish();
    return WM_OK;
}

//=== Разделяемая сетка терминала ===
//Сетка ячеек слота tty (WM_OP_TTY_OPEN) живет в непрерывном физическом блоке (pmm_alloc_pages):
//Страница 0 - заголовок wm_tty_shdr_t (зеркало состояния tty_t),
//страницы 1..N - сама матрица (раскладка console_cell_t, строка - stride ячеек).
//Ядро - единственный писатель: Ячейки правит тракт вывода
//(matrix указывает на блок через identity-окно, VA == PA),
//заголовок освежают mark/tick/query.
//WM читает ячейки и состояние напрямую через user-окно WM_TTY_SH_VA_BASE
//(замаплено при TTY_OPEN в каталог WM только для чтения) -
//пока терминал молчит, 0 syscall на окно.
//TTY_QUERY вызывается при смене версии (bbox, свежие значения), TTY_GET_CELLS остался старым WM и фолбэком.
//Выделить блок не удалось - сетка в kernel heap (tty_ensure_matrix),
//заголовка нет (sh_va = 0), WM работает по-старому.

//Страниц матрицы: CONSOLE_ROWS x CONSOLE_COLS ячеек по 12 байт
#define WM_TTY_SH_FRAMES \
    ((CONSOLE_ROWS * CONSOLE_COLS * sizeof(console_cell_t) + PAGE_SIZE - 1) / PAGE_SIZE)

typedef struct
{
    volatile bool used;                //слот живет с разделяемой сеткой
    uint32_t phys;                     //базовый физический адрес блока (identity VA)
    uint32_t nframes;                  //страниц в блоке (1 заголовок + WM_TTY_SH_FRAMES)
} wm_tty_sh_t;

static wm_tty_sh_t wm_tty_sh[TTY_TERMINALS_COUNT];

extern volatile uint32_t tick_count;   //isr.c (как в kconsole.c)

//VA окна слота в Ring 3 WM (slot 1..TTY_TERMINALS_COUNT-1)
static uint32_t wm_tty_sh_base(uint32_t slot)
{
    return WM_TTY_SH_VA_BASE + (slot - 1) * WM_TTY_SH_SLOT_STEP;
}

//Заголовок слота через identity-окно: доступна ядру при любом CR3
//(user-окно есть только у WM - писать из чужого контекста через него нельзя)
static wm_tty_shdr_t *wm_tty_sh_hdr(uint32_t slot)
{
    return (wm_tty_shdr_t *)(uintptr_t)wm_tty_sh[slot].phys;
}

//Освежить зеркало состояния слота в заголовке.
//Порядок: Все поля, dirty_generation - последним (WM сравнивает версию до/после чтения.
//Разрыв пары полей на середине освежения - косметика следующего тика/запроса)
static void wm_tty_sh_sync_slot(uint32_t slot)
{
    if (slot >= TTY_TERMINALS_COUNT || !wm_tty_sh[slot].used) return;
    tty_t *t = &tty_terminals[slot];
    wm_tty_shdr_t *h = wm_tty_sh_hdr(slot);
    h->stride    = CONSOLE_COLS;
    h->cols      = t->console_cols;
    h->rows      = t->console_rows;
    h->cell_w    = t->cell_w;
    h->cell_h    = t->cell_h;
    h->cursor_col    = t->cell_w ? t->cursor_x / t->cell_w : 0;
    h->cursor_row    = t->cell_h ? t->cursor_y / t->cell_h : 0;
    h->cursor_code   = t->cursor_code;
    h->cursor_period = t->cursor_tick_count;
    h->tick_count    = tick_count;
    h->fgcolor   = t->fgcolor;
    h->bgcolor   = t->bgcolor;
    h->kernel_line_active = t->kernel_line_active ? 1u : 0u;
    h->line_edit_active   = t->line_edit_active ? 1u : 0u;
    h->dirty_generation = t->dirty_generation;
}

//Таймер IRQ: освежить зеркала всех слотов (курсор двигается и без правки ячеек -
//стрелки в редакторе строки, ANSI-позиционирование)
void wm_tty_sh_tick(void)
{
    for (uint32_t i = 1; i < TTY_TERMINALS_COUNT; i++)
    {
        if (wm_tty_sh[i].used) wm_tty_sh_sync_slot(i);
    }
}

//Зеркало версии изменений (вызывается из tty_mark_dirty / tty_mark_dirty_all):
//WM обнаруживает смену сетки без syscall - версия в заголовке растет синхронно
//с tty_t (отметка идет после правки ячеек - порядок seqlock соблюден)
void wm_tty_sh_mark(tty_t *t)
{
    if (!t) return;
    uint32_t slot = (uint32_t)(t - tty_terminals);
    if (slot >= TTY_TERMINALS_COUNT || !wm_tty_sh[slot].used) return;
    wm_tty_sh_hdr(slot)->dirty_generation = t->dirty_generation;
}

//Выделить слоту разделяемую сетку:
//Непрерывный блок заголовок+матрица, окно Ring 3 только для чтения в каталоге WM.
//false - страниц не нашлось (WM получит sh_va = 0 и пойдет через syscalls)
static bool wm_tty_sh_alloc(uint32_t slot)
{
    if (slot == 0 || slot >= TTY_TERMINALS_COUNT) return false;
    wm_tty_sh_t *s = &wm_tty_sh[slot];
    if (s->used || !current_task) return false;

    uint32_t n = 1 + (uint32_t)WM_TTY_SH_FRAMES;
    uint32_t phys = (uint32_t)(uintptr_t)pmm_alloc_pages(n);
    if (!phys) return false;

    //Каркас заголовка: Значения состояния заполнит wm_tty_sh_sync_slot
    wm_tty_shdr_t *h = (wm_tty_shdr_t *)(uintptr_t)phys;
    memset(h, 0, sizeof(*h));
    h->magic  = WM_TTY_SH_MAGIC;
    h->stride = CONSOLE_COLS;

    //Окно Ring 3 без PAGE_WRITE: Единственный писатель - ядро
    uint32_t flags = PAGE_PRESENT | PAGE_USER;
    page_directory_t *dir = current_task->page_dir;
    for (uint32_t i = 0; i < n; i++)
    {
        vmm_map_page(dir, wm_tty_sh_base(slot) + i * PAGE_SIZE,
                     phys + i * PAGE_SIZE, flags);
        if (vmm_get_phys_addr(dir, wm_tty_sh_base(slot) + i * PAGE_SIZE) !=
                ((phys + i * PAGE_SIZE) & 0xFFFFF000))
        {
            wm_gui_unmap_range(dir, wm_tty_sh_base(slot), i + 1);
            pmm_free_pages((void *)(uintptr_t)phys, n);
            return false;
        }
    }

    //Точка публикации: Флаг последним - IRQ-зеркало увидит готовый заголовок
    s->phys    = phys;
    s->nframes = n;
    tty_t *t = &tty_terminals[slot];
    t->matrix = (console_cell_t (*)[CONSOLE_COLS])(uintptr_t)(phys + PAGE_SIZE);
    t->matrix_alloc = false;   //матрица не в kernel heap - kfree не вызывается
    s->used = true;
    return true;
}

//Освободить разделяемую сетку слота (TTY_CLOSE / UNREGISTER / смерть WM):
//Флаг гасим первым (IRQ-зеркало перестает писать),
//окно Ring 3 снимаем у текущего WM (TTY_CLOSE/UNREGISTER - его syscall.
//При смерти WM каталог уничтожается вместе с задачей),
//физические страницы возвращаются PMM.
void wm_tty_sh_release(uint32_t slot)
{
    if (slot >= TTY_TERMINALS_COUNT) return;
    wm_tty_sh_t *s = &wm_tty_sh[slot];
    if (!s->used) return;
    s->used = false;
    tty_t *t = &tty_terminals[slot];
    t->matrix = NULL;
    t->matrix_alloc = false;
    if (current_task && wm_reg.registered &&
            current_task->pid == wm_reg.owner_pid)
    {
        wm_gui_unmap_range(current_task->page_dir, wm_tty_sh_base(slot),
                           s->nframes);
    }
    pmm_free_pages((void *)(uintptr_t)s->phys, s->nframes);
    s->phys    = 0;
    s->nframes = 0;
}

//=== Разделяемая мышь ===
//Состояние курсора в разделяемой странице:
//Ядро публикует его по тику таймера (после опроса mouse.drv в schedule(), контекст IRQ0, под cli),
//WM читает x/y/buttons напрямую через user-окно WM_MOUSE_SH_VA_BASE
//(только чтение, отображает WM_OP_MOUSE_MAP).
//SYS_MOUSE_GET/POLL остались старым клиентам и фолбэком (sh_va = 0).

//Физическая страница заголовка wm_mouse_shdr_t.
//Ядро пишет через identity-окно (VA == PA), доступное при любом CR3.
//0 - страница не выделена (WM_OP_MOUSE_MAP ни разу не звался): Публикация не работает.
//Страница паркуется на время жизни системы (4 КБ)
static uint32_t wm_mouse_sh_phys = 0;

//Счетчик нажатий левой кнопки (поле press_seq разделяемой страницы):
//наращивается по дельте НАКОПИТЕЛЬНОГО счетчика нажатий драйвера мыши
//(ABI v3, get_press_stats) либо, на старом драйвере, по переходу кнопки
//на тиковом срезе. Срез счетчика позволяет WM детектировать нажатия,
//у которых фаза кнопки легла целиком между двумя опросами страницы
//(клик короче периода опроса WM не пропадает)
//Вместе со счетчиком запоминается позиция курсора в момент нажатия
//(press_x/press_y страницы)
static uint32_t wm_mouse_press_seq = 0;
static uint32_t wm_mouse_prev_buttons = 0;
static int32_t  wm_mouse_press_x = 0;
static int32_t  wm_mouse_press_y = 0;
//Тик, в котором учтена последняя пачка нажатий (для поля press_tick страницы):
//WM меряет окно двойного клика между тиками нажатий - независимо от того,
//как давно он сам опрашивал страницу
static uint32_t wm_mouse_press_tick = 0;

//Срез накопительного счетчика нажатий драйвера (get_press_stats) на прошлом
//учете. Дельта между срезами - нажатия, произошедшие с прошлого учета:
//опросы могут пропускаться (спавн и смена режима держат блокировку
//планировщика несколько тиков), пакетный счет драйвера такие клики не теряет
static uint32_t wm_mouse_press_total = 0;

//Учет нажатий левой кнопки (вызывается из schedule() после опроса mouse.drv).
//x/y - позиция курсора, которую отдал опрос этого же тика.
void wm_mouse_note_buttons(int32_t x, int32_t y, uint32_t buttons)
{
    uint32_t efl;
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(efl) :: "memory");

    //ABI v3: Точный счет нажатий на уровне пакетов драйвера.
    //Дельта накопительного счетчика между учетами - все нажатия с прошлого раза:
    //Клики короче тика, клики во время спавна (вычитка кольца после
    //блокировки отдает пачку пакетов - пакетный переход в пачке виден)
    //и нажатия, потребленные чужими опросниками SYS_MOUSE_*.
    //Позиция - замер драйвера по пакету нажатия, точнее тикового среза
    if (mouse_driver_api && mouse_driver_api->version >= 3u &&
            mouse_driver_api->get_press_stats)
    {
        uint32_t total = 0;
        int16_t px = 0, py = 0;
        if (mouse_driver_api->get_press_stats(&total, &px, &py) == 0)
        {
            uint32_t delta = total - wm_mouse_press_total;
            if (delta != 0)
            {
                wm_mouse_press_seq += delta;
                wm_mouse_press_x = px;
                wm_mouse_press_y = py;
                wm_mouse_press_tick = tick_count;
                //Диагностика в COM (comdebug.c, вывод polling-овый - безопасен из IRQ)
                /*com_puts("[MOUSE] press +");
                com_puthex(delta);
                com_puts(" seq=");
                com_puthex(wm_mouse_press_seq);
                com_puts(" tick=");
                com_puthex(tick_count);
                com_puts(" pos=");
                com_puthex((uint32_t)(int32_t)px);
                com_puts(",");
                com_puthex((uint32_t)(int32_t)py);
                */
                if (mouse_driver_api->debug3)
                {
                    //resync-события драйвера (живой счетчик, api.debug3):
                    //растет = поток байтов потерял границу пакета
                    //com_puts(" resync=");
                    //com_puthex(mouse_driver_api->debug3);
                }
                //com_puts("\n");
            }
            wm_mouse_press_total = total;
            __asm__ __volatile__("pushl %0; popfl" :: "r"(efl) : "memory");
            return;
        }
    }

    //Фолбэк (ABI < 3): Переход кнопки из отпущенной в нажатую по тиковому срезу.
    //Клики, чья фаза целиком легла в окно без опроса драйвера (спавн), такой учет не видит -
    //это и есть причина ABI v3
    if (!(wm_mouse_prev_buttons & 1u) && (buttons & 1u))
    {
        wm_mouse_press_seq++;
        wm_mouse_press_x = x;
        wm_mouse_press_y = y;
        wm_mouse_press_tick = tick_count;
    }
    wm_mouse_prev_buttons = buttons;
    __asm__ __volatile__("pushl %0; popfl" :: "r"(efl) : "memory");
}

//Публикация состояния курсора.
//Поля пишутся каждый тик (tick_count - живость страницы), версия увеличивается только при изменении
//состояния - покоящаяся мышь не дергает страницу
void wm_mouse_sh_publish(int32_t x, int32_t y, uint32_t buttons, uint32_t device_count)
{
    if (wm_mouse_sh_phys == 0) return;
    wm_mouse_shdr_t *h = (wm_mouse_shdr_t *)(uintptr_t)wm_mouse_sh_phys;
    if (h->magic != WM_MOUSE_SH_MAGIC) return;
    bool changed = (h->x != (uint32_t)x || h->y != (uint32_t)y ||
                    h->buttons != buttons || h->device_count != device_count);
    h->x            = (uint32_t)x;
    h->y            = (uint32_t)y;
    h->buttons      = buttons;
    h->device_count = device_count;
    h->press_x      = (uint32_t)wm_mouse_press_x;
    h->press_y      = (uint32_t)wm_mouse_press_y;
    h->press_seq    = wm_mouse_press_seq;
    h->press_tick   = wm_mouse_press_tick;
    h->tick_count   = tick_count;
    if (changed)
    {
        h->dirty_generation++;   //пишется последним
    }
}

void wm_user_init(void)
{
    memset(&wm_reg, 0, sizeof(wm_reg));
    memset(&wm_tty_sh, 0, sizeof(wm_tty_sh));
    for (uint32_t i = 0; i < WM_GUI_MAX; i++)
    {
        memset(&wm_gui_wins[i], 0, sizeof(wm_gui_wins[i]));
    }
    wm_hotkey_count = 0;
    wm_gui_grave_n = 0;
}

//=== Разделяемая клавиатура WM ===
//Зеркало очереди клавиатуры tty самого WM в одной странице (WM_OP_KBD_MAP, по образцу разделяемой мыши).
//Ядро пишет через identity-окно (VA == PA), доступное при любом CR3,
//WM читает через user-окно WM_KBD_SH_VA_BASE (только чтение).
//0 - страница не выделена (WM_OP_KBD_MAP ни разу не звался), notify не работает.
//Страница паркуется на время жизни системы (4 КБ)
static uint32_t wm_kbd_sh_phys = 0;

//Обновить зеркало после изменения очереди клавиатуры tty t.
//Зеркалит только очередь tty самого WM (другие tty WM не видны).
//Вызывается из перекачки (kconsole.c), хоткеев и чтения WM'ом.
void wm_kbd_sh_notify(tty_t *t)
{
    if (wm_kbd_sh_phys == 0) return;
    if (!wm_reg.registered || wm_reg.owner_tty >= TTY_TERMINALS_COUNT) return;
    if (t != &tty_terminals[wm_reg.owner_tty]) return;
    wm_kbd_shdr_t *h = (wm_kbd_shdr_t *)(uintptr_t)wm_kbd_sh_phys;
    if (h->magic != WM_KBD_SH_MAGIC) return;
    h->press_count = t->kbd_press_count;
    h->head        = t->kbd_head;
    h->tail        = t->kbd_tail;
    h->generation++;
}

//=== Разделяемая сводка GUI-слотов ===
//Структурный снимок множества GUI-слотов в одной странице
//(WM_OP_STATE_MAP, по образцу разделяемой мыши).
//Ядро пишет через identity-окно, WM читает через user-окно
//WM_STATE_SH_VA_BASE (только чтение).
//Публикация - при каждом изменении слота (открытие/закрытие/ресайз),
//контент здесь не живет (WM_OP_STATE_MAP выделяет страницу)
static uint32_t wm_state_sh_phys = 0;

//Заполнить страницу снимком множества слотов (индекс i = слот win_id i + 1)
void wm_state_sh_publish(void)
{
    if (wm_state_sh_phys == 0) return;
    wm_state_shdr_t *h = (wm_state_shdr_t *)(uintptr_t)wm_state_sh_phys;
    if (h->magic != WM_STATE_SH_MAGIC) return;
    for (uint32_t i = 0; i < WM_GUI_MAX; i++)
    {
        wm_gui_win_t *g = &wm_gui_wins[i];
        h->state[i]     = g->used ? 1u : 0u;
        h->shared[i]    = g->shared ? 1u : 0u;
        h->w[i]         = g->w;
        h->h[i]         = g->h;
        h->cpp[i]       = g->cpp;
        h->owner_pid[i] = g->owner_pid;
        h->owner_tty[i] = g->owner_tty;
    }
    h->generation++;
}

//Делегированный режим: Экран принадлежит процессу-WM.
//Пока WM не зарегистрирован, экран свободен.
//После регистрации рисовать может только процесс-WM
bool wm_fb_locked(void)
{
    return wm_reg.registered &&
           (!current_task || wm_reg.owner_pid != current_task->pid);
}

//=== Смерть WM: Запрос фоллбека ===

void wm_user_on_task_death(uint32_t pid)
{
    //GUI-слоты умершего клиента закрываются всегда (WM узнает через WIN_QUERY)
    wm_gui_cleanup_pid(pid);

    if (!wm_reg.registered || wm_reg.owner_pid != pid) return;
    //Реестр гасим сразу, остальную развалку делает watchdog-поток (task.c)
    //в безопасном контексте задачи:
    //kill процессов окон, закрытие слотов, консольный режим, респавн shell из boot.cfg
    wm_reg.registered = false;
    wm_hotkey_count = 0;
    wm_fb_pages = 0;   //каталог WM уничтожается вместе с задачей
    kernel_wm_respawn_req = 1;
    com_puts("[WM] window manager died, console fallback requested\n");
}

//=== Хоткеи: Маршрутизация событий клавиатуры ===

//Положить событие в ринг tty WM (та же дисциплина cli, что в kconsole_kbd_pump)
static void wm_push_event(uint32_t packed)
{
    if (wm_reg.owner_tty >= TTY_TERMINALS_COUNT) return;
    tty_t *t = &tty_terminals[wm_reg.owner_tty];
    uint32_t efl;
    __asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(efl) : : "memory");
    uint32_t next = (t->kbd_head + 1) % TTY_KBD_BUF_SIZE;
    if (next != t->kbd_tail)
    {
        t->kbd_buf[t->kbd_head] = packed;
        t->kbd_head = next;
        if ((packed >> 8) == 1) t->kbd_press_count++;
    }
    __asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(efl) : "memory");
    wm_kbd_sh_notify(t);
}

bool wm_user_hotkey_route(uint32_t packed)
{
    if (!wm_reg.registered) return false;
    for (uint32_t i = 0; i < wm_hotkey_count; i++)
    {
        if (wm_hotkeys[i] == packed)
        {
            wm_push_event(packed);
            return true;
        }
    }
    return false;
}

//=== Запрос останова ===

//Уведомление WM о том, что halt уперся в открытые файлы
//(вызывает SYS_HALT_OS при HALT_ERR_OPEN_FILES):
//В очередь клавиатуры tty WM уходит зарезервированное событие WM_KBD_EV_SHUTDOWN (как хоткей).
//WM закрывает свои файлы (лог debug_log), повторная попытка halt проходит.
//Система продолжает работать - останавливает ее повторный halt,
//когда файлы закрыты.
//WM не зарегистрирован - операция не совершается
void wm_user_shutdown_notify(void)
{
    if (!wm_reg.registered) return;
    wm_push_event(WM_KBD_EV_SHUTDOWN);
}

//=== Утилиты процессов ===

//Поиск задачи по pid в кольце ready_queue (NULL - нет такой/она уже убирается)
static task_t *wm_find_task(uint32_t pid)
{
    if (pid == 0 || !ready_queue) return NULL;
    uint32_t ring_efl;
    TASK_RING_SAVE(ring_efl);
    task_t *start = ready_queue;
    task_t *t = start;
    do
    {
        if (t->pid == pid) { TASK_RING_RESTORE(ring_efl); return t; }
        t = t->next;
    }
    while (t != start);
    TASK_RING_RESTORE(ring_efl);
    return NULL;
}

//Видимость процесса вызывающему (политика SYS_PROC).
//UID_NOBODY не видит никого, su видит всех, юзер - только свои пользовательские задачи
static bool wm_proc_visible(task_t *caller, task_t *target)
{
    if (!caller || !target) return false;
    if (caller->uid == UID_NOBODY) return false;
    if (caller->su) return true;
    if (target->pid == 0 || target->type == TASK_DRIVER) return false;
    return target->uid == caller->uid;
}

//Внешнее убийство задачи:
//TERMINATED + гашение cooked-редактора её tty
//(мигающий курсор набора строки умирает вместе с процессом).
//Текущую задачу так не убивают - вызывающий сам делает exit (как SYS_EXIT)
void wm_user_kill_task(task_t *t)
{
    if (!t || t->pid == 0) return;
    task_mark_dead(t);
    if (t->tty_id < TTY_TERMINALS_COUNT)
    {
        tty_t *tty = &tty_terminals[t->tty_id];
        if (tty->cooked_reader_pid == t->pid)
        {
            tty->kernel_line_active = false;
            tty->cooked_reader_pid = 0;
        }
    }
}

//Копия строки из Ring 3 с постраничной проверкой маппинга
//(строка может пересекать границу 4К - page fault в ядре недопустим)
static int wm_copy_user_str(const char *ustr, char *out, uint32_t max_len)
{
    if (!ustr || !out) return WM_ERR_BADARG;
    for (uint32_t i = 0; i < max_len - 1; i++)
    {
        //Каждая новая страница на пути строки должна быть замаплена
        if ((((uint32_t)ustr + i) & (PAGE_SIZE - 1)) == 0 &&
                !drv_user_check_ptr((uint32_t)(ustr + i), 1))
        {
            return WM_ERR_BADARG;
        }
        char c = ustr[i];
        out[i] = c;
        if (c == '\0') return WM_OK;
    }
    out[max_len - 1] = '\0';
    return WM_OK;
}

//Заполнение wm_proc_info_t из task_t (pid уже должен быть проставлен)
static void wm_fill_proc_info(task_t *t, wm_proc_info_t *out)
{
    out->pid    = t->pid;
    out->ppid   = t->ppid;
    out->uid    = t->uid;
    out->gid    = t->gid;
    out->su     = t->su;
    out->tty_id = t->tty_id;
    out->state  = t->state;
    memset(out->name, 0, sizeof(out->name));
    for (uint32_t i = 0; i < sizeof(out->name) - 1 && t->name[i] != '\0'; i++)
    {
        out->name[i] = t->name[i];
    }
}

//=== SYS_WM_IOCTL ===
void systemcall_wm_ioctl(struct regs *r)
{
    uint32_t op   = r->ebx;
    void    *uarg = (void *)r->ecx;
    uint32_t size = r->edx;

    if (!current_task)
    {
        r->eax = (uint32_t)WM_ERR_PERM;
        return;
    }

    //QUERY - состояние подсистемы, доступно всем процессам (и до регистрации):
    //eax = 1 - WM зарегистрирован, экран в делегированном режиме, 0 - экран свободен
    if (op == WM_OP_QUERY)
    {
        r->eax = wm_reg.registered ? 1u : 0u;
        return;
    }

    //REGISTER - единственная операция до регистрации (и запускает её)
    if (op == WM_OP_REGISTER)
    {
        if (current_task->uid == UID_NOBODY)
        {
            r->eax = (uint32_t)WM_ERR_PERM;
            return;
        }
        if (wm_reg.registered)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        wm_reg.registered = true;
        wm_reg.owner_pid  = current_task->pid;
        wm_reg.owner_tty  = (current_task->tty_id < TTY_TERMINALS_COUNT)
                            ? current_task->tty_id : 0;
        wm_reg.owner_uid  = current_task->uid;
        wm_reg.owner_gid  = current_task->gid;
        wm_reg.owner_su   = current_task->su;
        wm_hotkey_count   = 0;
        //Новый WM - новый каталог: Прямой LFB еще не отображен
        //(старый каталог умершего WM уже развален)
        wm_fb_pages = 0;
        //Делегированный режим:
        //Экран рисует WM.
        //Все слоты помечаем изменёнными - WM заберет сетки при первом проходе
        for (int i = 0; i < TTY_TERMINALS_COUNT; i++)
        {
            tty_mark_dirty_all(&tty_terminals[i]);
        }
        kbd_focus_tty = 0;
        kconsole_set_delegated(true);
        //Живые разделяемые слоты клиентов переживают смену WM:
        //Новому WM нужны отображения их заголовков и канвасов в его каталоге
        for (uint32_t i = 0; i < WM_GUI_MAX; i++)
        {
            wm_gui_win_t *g = &wm_gui_wins[i];
            if (!g->used || !g->shared) continue;
            uint32_t base = wm_gui_sh_base(i);
            uint32_t pflags = PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
            vmm_map_page(current_task->page_dir, base, g->ctl_phys, pflags);
            wm_gui_map_range(current_task->page_dir,
                             base + WM_GUI_SH_CANVAS_OFF, g->frames, g->nframes);
        }
        com_puts("[WM] registered, pid=");
        com_puthex(wm_reg.owner_pid);
        com_puts("\n");
        r->eax = WM_OK;
        return;
    }

    //=== GUI-слоты: Клиентские операции ===
    //WIN_OPEN/CLOSE/PUT/QUERY/GET_EVENTS - любому залогиненному клиенту.
    //WIN_GET (15) и WIN_PUSH_EVENTS (17) лежат внутри диапазона 12..18, но предназначены только WM
    if (op >= WM_OP_WIN_OPEN && op <= WM_OP_WIN_GET_EVENTS &&
            op != WM_OP_WIN_GET && op != WM_OP_WIN_PUSH_EVENTS)
    {
        //Общие проверки: uarg и залогиненность (UID_NOBODY окон не открывает)
        if (current_task->uid == UID_NOBODY)
        {
            r->eax = (uint32_t)WM_ERR_PERM;
            return;
        }

        switch (op)
        {
        case WM_OP_WIN_OPEN:
        {
            if (!uarg || size < sizeof(wm_win_open_arg_t) ||
                    !drv_user_check_ptr((uint32_t)uarg, size))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            wm_win_open_arg_t *a = (wm_win_open_arg_t *)uarg;
            bool want_sh = (a->want_sh != 0);

            //Композировать некому: Прямые fb-сисколлы и так свободны
            if (!wm_reg.registered)
            {
                r->eax = (uint32_t)WM_ERR_STATE;
                return;
            }
            gr_mode_info_t m;
            uint32_t cpp = wm_gui_fb_mode(&m);
            if (cpp == 0)
            {
                r->eax = (uint32_t)WM_ERR_STATE;
                return;
            }
            //Размер контента: Лимит пикселей и не больше экрана
            if (a->w == 0 || a->h == 0 ||
                    (uint64_t)a->w * (uint64_t)a->h > WM_GUI_MAX_PIX ||
                    a->w > m.xres || a->h > m.yres)
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            int slot = -1;
            for (uint32_t i = 0; i < WM_GUI_MAX; i++)
            {
                if (!wm_gui_wins[i].used) { slot = (int)i; break; }
            }
            if (slot < 0)
            {
                r->eax = (uint32_t)WM_ERR_STATE;   //Свободных слотов нет
                return;
            }
            //Отложенное освобождение: Страницы прошлых закрытий слотов.
            //К этому моменту все задачи много раз сменили CR3 - устаревших переводов TLB больше нет
            wm_gui_grave_flush();

            wm_gui_win_t *g = &wm_gui_wins[slot];
            memset(g, 0, sizeof(*g));
            g->used      = true;
            g->owner_pid = current_task->pid;
            g->owner_tty = (current_task->tty_id < TTY_TERMINALS_COUNT)
                           ? current_task->tty_id : 0;
            g->w   = a->w;
            g->h   = a->h;
            g->cpp = cpp;
            g->dirty_generation = 1;
            g->bbox_x0 = 0;
            g->bbox_y0 = 0;
            g->bbox_x1 = a->w - 1;
            g->bbox_y1 = a->h - 1;
            g->dirty_any = true;

            //Разделяемый канвас: Заголовок + канвас мапятся клиенту и WM, ядро
            //пиксели не хранит и не копирует.
            //Не вышло (нет страниц/памяти под таблицы/WM умирает) - фолбэк на ядерный буфер
            bool shared = false;
            if (want_sh)
            {
                shared = (wm_gui_open_shared(g, (uint32_t)slot, a->w, a->h) == 0);
            }
            if (!shared)
            {
                uint8_t *buf = (uint8_t *)kmalloc(a->w * a->h * cpp);
                if (!buf)
                {
                    memset(g, 0, sizeof(*g));
                    r->eax = (uint32_t)WM_ERR_NOMEM;
                    return;
                }
                wm_gui_fill_face(buf, a->w, a->h, cpp);
                g->pix = buf;
            }

            //Заголовок окна от клиента, иначе имя процесса
            if (a->title && wm_copy_user_str(a->title, g->title, sizeof(g->title)) != WM_OK)
            {
                g->title[0] = '\0';
            }
            if (g->title[0] == '\0')
            {
                for (uint32_t i = 0;
                        i < sizeof(g->title) - 1 && current_task->name[i] != '\0'; i++)
                {
                    g->title[i] = current_task->name[i];
                }
                g->title[sizeof(g->title) - 1] = '\0';
            }
            a->win_id = (uint32_t)slot + 1;
            a->cpp    = cpp;
            a->sh_va  = shared ? wm_gui_sh_base((uint32_t)slot) : 0;
            com_puts("[WM] gui slot opened, id=");
            com_puthex(a->win_id);
            com_puts(" pid=");
            com_puthex(g->owner_pid);
            com_puts(shared ? " shared\n" : " kernbuf\n");
            //Снимок множества слотов изменился (WM_OP_STATE_MAP)
            wm_state_sh_publish();
            r->eax = WM_OK;
            return;
        }

        case WM_OP_WIN_QUERY:
        {
            if (!uarg || size < sizeof(wm_win_info_arg_t) ||
                    !drv_user_check_ptr((uint32_t)uarg, size))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            wm_win_info_arg_t *a = (wm_win_info_arg_t *)uarg;
            wm_gui_win_t *g = wm_gui_by_id(a->win_id);
            if (!g)
            {
                //Мягкий ответ - слота нет (не открыт или уже закрыт)
                a->state = 0;
                r->eax = WM_OK;
                return;
            }
            a->state   = 1;
            a->w   = g->w;
            a->h   = g->h;
            a->cpp = g->cpp;
            a->owner_pid = g->owner_pid;
            a->owner_tty = g->owner_tty;
            for (uint32_t i = 0; i < sizeof(a->title); i++) a->title[i] = g->title[i];

            //Разделяемый слот: У ядра нет своего буфера, живые значения - в заголовке.
            //Освежаем зеркало, если окно слота замаплено в активном каталоге
            //(владелец или WM - третья задача заголовок не видит)
            bool can_ctl = false;
            if (g->shared)
            {
                can_ctl = (current_task->pid == g->owner_pid ||
                           current_task->pid == wm_reg.owner_pid) &&
                          wm_gui_sh_mapped(a->win_id - 1);
                if (can_ctl)
                {
                    wm_gui_sh_refresh(g, a->win_id - 1);
                }
            }

            a->dirty_generation = g->dirty_generation;
            if (g->dirty_any)
            {
                a->bbox_x = g->bbox_x0;
                a->bbox_y = g->bbox_y0;
                a->bbox_w = g->bbox_x1 - g->bbox_x0 + 1;
                a->bbox_h = g->bbox_y1 - g->bbox_y0 + 1;
            }
            else
            {
                a->bbox_x = 0;
                a->bbox_y = 0;
                a->bbox_w = 0;
                a->bbox_h = 0;
            }
            //Сброс прямоугольника перерисовки: legacy - любому, shared - тому,
            //кто видит заголовок (иначе сброс не доходит до канваса)
            if (a->reset_bbox && (!g->shared || can_ctl))
            {
                g->dirty_any = false;
                if (g->shared && can_ctl)
                {
                    wm_gui_shdr_t *sh = wm_gui_shdr(a->win_id - 1);
                    if (sh->magic == WM_GUI_SH_MAGIC)
                    {
                        sh->bbox_w = 0;
                        sh->bbox_h = 0;
                    }
                }
            }
            a->sh_va = g->shared ? wm_gui_sh_base(a->win_id - 1) : 0;
            r->eax = WM_OK;
            return;
        }

        case WM_OP_WIN_PUT:
        {
            if (!uarg || size < sizeof(wm_win_pix_arg_t) ||
                    !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_pix_arg_t)))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            wm_win_pix_arg_t *a = (wm_win_pix_arg_t *)uarg;
            wm_gui_win_t *g = wm_gui_by_id(a->win_id);
            if (!g)
            {
                r->eax = (uint32_t)WM_ERR_STATE;
                return;
            }
            if (g->owner_pid != current_task->pid)
            {
                r->eax = (uint32_t)WM_ERR_PERM;
                return;
            }
            if (!a->pix || !wm_gui_rect_ok(g, a))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            //Построчная копия из Ring 3:
            //Каждая строка региона обязана быть замаплена у клиента (page fault в ядре недопустим).
            //В источнике учитывается y региона:
            //Клиент отдает весь канвас с pitch, строка региона rr лежит в строке канваса (a->y + rr)
            uint32_t rowbytes = a->w * g->cpp;
            uint32_t sx = a->x * g->cpp;
            //Разделяемый слот: Приемник - окно слота в каталоге клиента
            //(владелец текущий, окно замаплено).
            //Новые клиенты сюда не приходят - utty_win_put копирует сам, без syscall
            if (g->shared && !wm_gui_sh_mapped(a->win_id - 1))
            {
                r->eax = (uint32_t)WM_ERR_STATE;
                return;
            }
            uint8_t *dst = g->shared ? wm_gui_sh_canvas(a->win_id - 1) : g->pix;
            for (uint32_t rr = 0; rr < a->h; rr++)
            {
                const uint8_t *srow = (const uint8_t *)a->pix
                                      + (size_t)(a->y + rr) * a->pitch + sx;
                if (!drv_user_check_ptr((uint32_t)srow, rowbytes))
                {
                    r->eax = (uint32_t)WM_ERR_BADARG;
                    return;
                }
                memcpy(dst + ((size_t)(a->y + rr) * g->w + a->x) * g->cpp,
                       srow, rowbytes);
            }
            if (g->shared)
            {
                wm_gui_sh_mark(g, a->win_id - 1, a->x, a->y, a->w, a->h);
            }
            else
            {
                wm_gui_mark(g, a->x, a->y, a->w, a->h);
            }
            r->eax = WM_OK;
            return;
        }

        case WM_OP_WIN_CLOSE:
        {
            if (!uarg || size < sizeof(wm_win_pix_arg_t) ||
                    !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_pix_arg_t)))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            wm_win_pix_arg_t *a = (wm_win_pix_arg_t *)uarg;
            wm_gui_win_t *g = wm_gui_by_id(a->win_id);
            if (!g)
            {
                r->eax = (uint32_t)WM_ERR_STATE;
                return;
            }
            //Владелец или WM
            if (g->owner_pid != current_task->pid &&
                    current_task->pid != wm_reg.owner_pid)
            {
                r->eax = (uint32_t)WM_ERR_PERM;
                return;
            }
            wm_gui_reset(a->win_id - 1);
            r->eax = WM_OK;
            return;
        }

        case WM_OP_WIN_GET_EVENTS:
        {
            if (!uarg || size < sizeof(wm_win_ev_arg_t) ||
                    !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_ev_arg_t)))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            wm_win_ev_arg_t *a = (wm_win_ev_arg_t *)uarg;
            wm_gui_win_t *g = wm_gui_by_id(a->win_id);
            if (!g)
            {
                r->eax = (uint32_t)WM_ERR_STATE;
                return;
            }
            if (g->owner_pid != current_task->pid)
            {
                r->eax = (uint32_t)WM_ERR_PERM;
                return;
            }
            if (a->max == 0)
            {
                r->eax = 0;
                return;
            }
            if (!a->events ||
                    !drv_user_check_ptr((uint32_t)a->events, a->max * sizeof(uint32_t)))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            //Разделяемый слот: Кольцо в заголовке (владелец текущий - окно замаплено).
            //новые клиенты читают ринг сами
            if (g->shared)
            {
                if (!wm_gui_sh_mapped(a->win_id - 1))
                {
                    r->eax = (uint32_t)WM_ERR_STATE;
                    return;
                }
                r->eax = wm_gui_sh_ev_pop(a->win_id - 1, a->events, a->max);
                return;
            }
            r->eax = wm_gui_ev_pop(g, a->events, a->max);
            return;
        }

        default:
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
    }

    //Все остальные операции - только зарегистрированному WM
    if (!wm_reg.registered || wm_reg.owner_pid != current_task->pid)
    {
        r->eax = (uint32_t)WM_ERR_STATE;
        return;
    }

    switch (op)
    {
    case WM_OP_UNREGISTER:
    {
        //Чистое завершение:
        //Открытые слоты окон закрываются (WM обязан был убить их процессы),
        //хоткеи сбрасываются, экран возвращается ядру.
        //Прямой LFB снимаем: WM больше не хозяин экрана - рисовать в
        //видеопамять он права не имеет (WM текущ - invlpg внутри vmm_unmap_page)
        if (wm_fb_pages > 0)
        {
            for (uint32_t i = 0; i < wm_fb_pages; i++)
            {
                vmm_unmap_page(current_task->page_dir,
                               WM_FB_VA_BASE + i * PAGE_SIZE);
            }
            wm_fb_pages = 0;
        }
        //Разделяемая мышь (фаза D): окно снимаем (WM текущ - invlpg внутри
        //vmm_unmap_page), физическая страница паркуется - новый WM отобразит
        //ее заново при WM_OP_MOUSE_MAP
        if (vmm_get_phys_addr(current_task->page_dir, WM_MOUSE_SH_VA_BASE) != 0)
        {
            vmm_unmap_page(current_task->page_dir, WM_MOUSE_SH_VA_BASE);
        }
        for (uint32_t i = 1; i < TTY_TERMINALS_COUNT; i++)
        {
            if (tty_terminals[i].wm_open) tty_wm_close_slot(i);
        }
        wm_hotkey_count = 0;
        kbd_focus_tty = 0;
        wm_reg.registered = false;
        kconsole_set_delegated(false);
        com_puts("[WM] unregistered\n");
        r->eax = WM_OK;
        return;
    }

    case WM_OP_TTY_OPEN:
    {
        if (!uarg || size < sizeof(wm_tty_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_tty_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_tty_arg_t *a = (wm_tty_arg_t *)uarg;
        uint32_t slot = a->tty_id;
        if (slot == WM_TTY_AUTO)
        {
            slot = 0;
            for (uint32_t i = 1; i < TTY_TERMINALS_COUNT; i++)
            {
                if (!tty_terminals[i].wm_open) { slot = i; break; }
            }
            if (slot == 0) { r->eax = (uint32_t)WM_ERR_STATE; return; }  //свободных нет
        }
        if (slot == 0 || slot >= TTY_TERMINALS_COUNT ||
                tty_terminals[slot].wm_open)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        //Разделяемая сетка (фаза C): блок заголовок+матрица, WM будет читать
        //ячейки и состояние напрямую. Не удалось - tty_wm_open_slot_sized
        //выделит сетку в kernel heap, WM получит sh_va = 0 (старый путь)
        wm_tty_sh_alloc(slot);
        if (!tty_wm_open_slot_sized(slot, a->cols, a->rows))
        {
            wm_tty_sh_release(slot);   //на всякий случай: сетка не пригодилась
            r->eax = (uint32_t)WM_ERR_NOMEM;
            return;
        }
        wm_tty_sh_sync_slot(slot);   //заголовок: геометрия/курсор/цвета/версия
        r->eax = slot;
        return;
    }

    case WM_OP_TTY_CLOSE:
    {
        if (!uarg || size < sizeof(wm_tty_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_tty_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_tty_arg_t *a = (wm_tty_arg_t *)uarg;
        uint32_t slot = a->tty_id;
        if (slot == 0 || slot >= TTY_TERMINALS_COUNT ||
                !tty_terminals[slot].wm_open)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        //На терминале не должно быть живых процессов - WM сначала сделает killtree
        if (ready_queue)
        {

            uint32_t ring_efl;
            TASK_RING_SAVE(ring_efl);
            task_t *start = ready_queue;
            task_t *t = start;
            do
            {
                if (t->tty_id == slot && t->pid != 0 &&
                        t->state != TASK_TERMINATED)
                {
                    TASK_RING_RESTORE(ring_efl);
                    r->eax = (uint32_t)WM_ERR_BUSY;
                    return;
                }
                t = t->next;
            }
            while (t != start);
            TASK_RING_RESTORE(ring_efl);
        }
        tty_wm_close_slot(slot);
        r->eax = WM_OK;
        return;
    }

    case WM_OP_TTY_SET_FOCUS:
    {
        if (!uarg || size < sizeof(wm_tty_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_tty_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_tty_arg_t *a = (wm_tty_arg_t *)uarg;
        uint32_t slot = a->tty_id;
        if (slot >= TTY_TERMINALS_COUNT ||
                (slot != 0 && !tty_terminals[slot].wm_open))
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        kbd_focus_tty = slot;
        r->eax = WM_OK;
        return;
    }

    case WM_OP_HOTKEY_SET:
    {
        if (!uarg || size < sizeof(wm_hotkey_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_hotkey_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_hotkey_arg_t *a = (wm_hotkey_arg_t *)uarg;
        if (a->count > WM_HOTKEY_MAX)
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_hotkey_count = a->count;
        for (uint32_t i = 0; i < a->count; i++)
        {
            wm_hotkeys[i] = a->events[i];
        }
        r->eax = WM_OK;
        return;
    }

    case WM_OP_TTY_BLIT:
    {
        if (!uarg || size < sizeof(wm_blit_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_blit_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_blit_arg_t *a = (wm_blit_arg_t *)uarg;
        if (a->tty_id >= TTY_TERMINALS_COUNT || !tty_terminals[a->tty_id].matrix ||
                (a->tty_id != 0 && !tty_terminals[a->tty_id].wm_open))
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        kconsole_blit_cells_to_fb(&tty_terminals[a->tty_id],
                                  a->row, a->col, a->rows, a->cols,
                                  a->x, a->y, a->fill_color);
        r->eax = WM_OK;
        return;
    }

    case WM_OP_TTY_QUERY:
    {
        if (!uarg || size < sizeof(wm_tty_info_t) ||
                !drv_user_check_ptr((uint32_t)uarg, size))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_tty_info_t *a = (wm_tty_info_t *)uarg;
        if (a->tty_id >= TTY_TERMINALS_COUNT)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        tty_t *t = &tty_terminals[a->tty_id];
        //Заголовку слота - самый свежий срез состояния: WM отвечает на смену
        //версии именно этим запросом
        wm_tty_sh_sync_slot(a->tty_id);
        a->state = (a->tty_id == 0) ? 1u : (t->wm_open ? 1u : 0u);
        a->cols   = t->console_cols;
        a->rows   = t->console_rows;
        a->cell_w = t->cell_w;
        a->cell_h = t->cell_h;
        a->cursor_col = t->cursor_x / t->cell_w;
        a->cursor_row = t->cursor_y / t->cell_h;
        a->cursor_code = t->cursor_code;
        a->cursor_period = t->cursor_tick_count;
        a->tick_count = tick_count;
        a->dirty_generation = t->dirty_generation;
        if (t->dirty_any)
        {
            a->bbox_row  = t->dirty_row0;
            a->bbox_col  = t->dirty_col0;
            a->bbox_rows = t->dirty_row1 - t->dirty_row0 + 1;
            a->bbox_cols = t->dirty_col1 - t->dirty_col0 + 1;
        }
        else
        {
            a->bbox_row = 0;
            a->bbox_col = 0;
            a->bbox_rows = 0;
            a->bbox_cols = 0;
        }
        a->fgcolor = t->fgcolor;
        a->bgcolor = t->bgcolor;
        a->kernel_line_active = t->kernel_line_active ? 1u : 0u;
        a->line_edit_active   = t->line_edit_active ? 1u : 0u;
        //Разделяемая сетка (фаза C): база окна слота
        a->sh_va = wm_tty_sh[a->tty_id].used ? wm_tty_sh_base(a->tty_id) : 0;
        if (a->reset_bbox) t->dirty_any = false;
        r->eax = WM_OK;
        return;
    }

    case WM_OP_TTY_GET_CELLS:
    {
        if (!uarg || size < sizeof(wm_cells_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_cells_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_cells_arg_t *a = (wm_cells_arg_t *)uarg;
        if (a->tty_id >= TTY_TERMINALS_COUNT || !tty_terminals[a->tty_id].matrix ||
                (a->tty_id != 0 && !tty_terminals[a->tty_id].wm_open))
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        tty_t *t = &tty_terminals[a->tty_id];
        uint32_t rows = a->rows, cols = a->cols;
        if (rows == 0 || cols == 0 || a->max_cells == 0 || !a->cells)
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        if (rows > t->console_rows - ((a->row < t->console_rows) ? a->row : t->console_rows) ||
                cols > t->console_cols - ((a->col < t->console_cols) ? a->col : t->console_cols) ||
                a->row >= t->console_rows || a->col >= t->console_cols)
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        //Копируем построчно, не выходя за буфер Ring 3
        uint32_t count = 0;
        for (uint32_t rr = 0; rr < rows && count < a->max_cells; rr++)
        {
            uint32_t line = cols;
            if (count + line > a->max_cells) line = a->max_cells - count;
            //Проверка буфера: Каждая строка ячеек лежит в памяти задачи
            if (!drv_user_check_ptr((uint32_t)(a->cells + count),
                                    line * sizeof(wm_cell_t)))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            memcpy(a->cells + count, &t->matrix[a->row + rr][a->col],
                   line * sizeof(wm_cell_t));
            count += line;
        }
        r->eax = count;
        return;
    }

    case WM_OP_TTY_SPAWN:
    {
        if (!uarg || size < sizeof(wm_spawn_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_spawn_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_spawn_arg_t *a = (wm_spawn_arg_t *)uarg;
        uint32_t slot = a->tty_id;
        if (slot >= TTY_TERMINALS_COUNT ||
                (slot != 0 && !tty_terminals[slot].wm_open) || !a->path)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        char k_path[128];
        char k_cmdline[256];
        memset(k_path, 0, sizeof(k_path));
        memset(k_cmdline, 0, sizeof(k_cmdline));
        if (wm_copy_user_str(a->path, k_path, sizeof(k_path)) != WM_OK)
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        if (k_path[0] == '\0')
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        if (a->cmdline &&
                wm_copy_user_str(a->cmdline, k_cmdline, sizeof(k_cmdline)) != WM_OK)
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        //Unix DAC: exec-право на файл (только для абсолютных путей)
        if (k_path[0] == '/')
        {
            int exec_res = vfs_check_perm(k_path, VFS_PERM_EXEC);
            if (exec_res != VFS_STATUS_OK)
            {
                r->eax = (uint32_t)WM_ERR_PERM;
                return;
            }
        }
        //Спавн под блокировкой планировщика (как SYS_SPAWN):
        //tty_id дочернему процессу проставляем до его первого запуска
        uint8_t saved_sched_lock = kernel_schedule_lock;
        kernel_schedule_lock = 1;
        task_t *new_task = task_spawn_from_file(k_path, USER_VA_BASE,
                                                k_cmdline[0] != '\0' ? k_cmdline : NULL);
        if (!new_task)
        {
            kernel_schedule_lock = saved_sched_lock;
            r->eax = (uint32_t)WM_ERR_NOMEM;
            return;
        }
        //Дитя WM получает терминал окна, а не tty спавнера (0)
        new_task->tty_id = slot;
        kernel_schedule_lock = saved_sched_lock;
        r->eax = new_task->pid;
        return;
    }

    case WM_OP_WIN_GET:
    {
        if (!uarg || size < sizeof(wm_win_pix_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_pix_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_win_pix_arg_t *a = (wm_win_pix_arg_t *)uarg;
        wm_gui_win_t *g = wm_gui_by_id(a->win_id);
        if (!g)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        if (!a->pix || !wm_gui_rect_ok(g, a))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        //Разделяемый слот: источник - окно слота в каталоге WM (WM текущ,
        //окно замаплено), новый chorus читает пиксели напрямую, без syscall
        if (g->shared && !wm_gui_sh_mapped(a->win_id - 1))
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        const uint8_t *src = g->shared ? wm_gui_sh_canvas(a->win_id - 1) : g->pix;
        //Построчная копия в буфер WM:
        //Каждая строка приемника обязана быть замаплена у WM (page fault в ядре недопустим).
        //В приемнике учитывается y региона: Cтрока региона rr лежит
        //в строке буфера WM (a->y + rr)
        uint32_t rowbytes = a->w * g->cpp;
        uint32_t sx = a->x * g->cpp;
        for (uint32_t rr = 0; rr < a->h; rr++)
        {
            const uint8_t *srow = src + ((size_t)(a->y + rr) * g->w + a->x) * g->cpp;
            uint8_t *drow = (uint8_t *)a->pix + (size_t)(a->y + rr) * a->pitch + sx;
            if (!drv_user_check_ptr((uint32_t)drow, rowbytes))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            memcpy(drow, srow, rowbytes);
        }
        r->eax = WM_OK;
        return;
    }

    case WM_OP_WIN_PUSH_EVENTS:
    {
        if (!uarg || size < sizeof(wm_win_ev_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_ev_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_win_ev_arg_t *a = (wm_win_ev_arg_t *)uarg;
        wm_gui_win_t *g = wm_gui_by_id(a->win_id);
        if (!g)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        if (a->count == 0)
        {
            r->eax = 0;
            return;
        }
        if (!a->events ||
                !drv_user_check_ptr((uint32_t)a->events, a->count * sizeof(uint32_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        //Разделяемый слот: Кольцо в заголовке (WM текущий - окно замаплено),
        //новый chorus пишет события в заголовок сам
        if (g->shared)
        {
            if (!wm_gui_sh_mapped(a->win_id - 1))
            {
                r->eax = (uint32_t)WM_ERR_STATE;
                return;
            }
            r->eax = wm_gui_sh_ev_push(a->win_id - 1, a->events, a->count);
            return;
        }
        r->eax = wm_gui_ev_push(g, a->events, a->count);
        return;
    }

    case WM_OP_WIN_RESIZE:
    {
        if (!uarg || size < sizeof(wm_win_resize_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_resize_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_win_resize_arg_t *a = (wm_win_resize_arg_t *)uarg;
        wm_gui_win_t *g = wm_gui_by_id(a->win_id);
        if (!g)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        //Формат экрана не должен был смениться с момента открытия слота
        gr_mode_info_t m;
        uint32_t cpp = wm_gui_fb_mode(&m);
        if (cpp == 0 || cpp != g->cpp)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        //Те же лимиты, что при WIN_OPEN
        if (a->w == 0 || a->h == 0 ||
                (uint64_t)a->w * (uint64_t)a->h > WM_GUI_MAX_PIX ||
                a->w > m.xres || a->h > m.yres)
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        if (a->w == g->w && a->h == g->h)
        {
            r->eax = WM_OK;   //размер не меняется
            return;
        }
        if (g->shared)
        {
            if (!wm_gui_sh_mapped(a->win_id - 1))
            {
                r->eax = (uint32_t)WM_ERR_STATE;   //WM не имеет отображения слота
                return;
            }
            r->eax = wm_gui_resize_shared(g, a->win_id - 1, a->w, a->h);
            return;
        }
        uint8_t *nb = (uint8_t *)kmalloc(a->w * a->h * cpp);
        if (!nb)
        {
            r->eax = (uint32_t)WM_ERR_NOMEM;
            return;
        }
        wm_gui_fill_face(nb, a->w, a->h, cpp);
        //Пересечение старого и нового контента (верх-лево) сохраняется
        uint32_t cw = (a->w < g->w) ? a->w : g->w;
        uint32_t ch = (a->h < g->h) ? a->h : g->h;
        for (uint32_t rr = 0; rr < ch; rr++)
        {
            memcpy(nb + (size_t)rr * a->w * cpp,
                   g->pix + (size_t)rr * g->w * cpp,
                   (size_t)cw * cpp);
        }
        kfree(g->pix);
        g->pix = nb;
        g->w   = a->w;
        g->h   = a->h;
        g->dirty_generation++;
        g->dirty_any = true;
        g->bbox_x0 = 0;
        g->bbox_y0 = 0;
        g->bbox_x1 = a->w - 1;
        g->bbox_y1 = a->h - 1;
        //Геометрия слота изменилась - обновляем снимок (WM_OP_STATE_MAP)
        wm_state_sh_publish();
        r->eax = WM_OK;
        return;
    }

    case WM_OP_TTY_RESIZE:
    {
        if (!uarg || size < sizeof(wm_tty_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_tty_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_tty_arg_t *a = (wm_tty_arg_t *)uarg;
        uint32_t slot = a->tty_id;
        if (slot >= TTY_TERMINALS_COUNT)
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        tty_t *t = &tty_terminals[slot];
        if (!t->matrix || (slot != 0 && !t->wm_open))
        {
            r->eax = (uint32_t)WM_ERR_STATE;
            return;
        }
        //Матрица всегда CONSOLE_COLS x CONSOLE_ROWS - меняется только видимый
        //размер консоли (память не перевыделяется)
        uint32_t cols = a->cols ? a->cols : CONSOLE_COLS;
        uint32_t rows = a->rows ? a->rows : CONSOLE_ROWS;
        if (cols > CONSOLE_COLS) cols = CONSOLE_COLS;
        if (rows > CONSOLE_ROWS) rows = CONSOLE_ROWS;
        if (cols == 0 || rows == 0)
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        if (t->console_cols == cols && t->console_rows == rows)
        {
            r->eax = WM_OK;   //размер не меняется
            return;
        }
        t->console_cols = cols;
        t->console_rows = rows;
        //Курсор и cooked-состояние клампятся в новые границы
        if (t->cursor_x >= cols * t->cell_w)   t->cursor_x = (cols - 1) * t->cell_w;
        if (t->cursor_y >= rows * t->cell_h)   t->cursor_y = (rows - 1) * t->cell_h;
        t->pending_wrap = false;
        if (t->kernel_end_row >= (int32_t)rows)      t->kernel_end_row = (int32_t)rows - 1;
        if (t->kernel_end_col >= (int32_t)cols)      t->kernel_end_col = (int32_t)cols - 1;
        if (t->kernel_cursor_row >= (int32_t)rows)   t->kernel_cursor_row = (int32_t)rows - 1;
        if (t->kernel_cursor_col >= (int32_t)cols)   t->kernel_cursor_col = (int32_t)cols - 1;
        tty_mark_dirty_all(t);
        wm_tty_sh_sync_slot(slot);   //заголовок: новая геометрия + версия всей сетки
        r->eax = WM_OK;
        return;
    }

    case WM_OP_WIN_SCAN:
    {
        //Сводка всех GUI-слотов одним вызовом:
        //WM опрашивает 8 слотов одним сисколлом за проход главного цикла
        if (!uarg || size < sizeof(wm_win_scan_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_scan_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_win_scan_arg_t *a = (wm_win_scan_arg_t *)uarg;
        for (uint32_t i = 0; i < WM_GUI_MAX; i++)
        {
            wm_win_scan_rec_t *rec = &a->win[i];
            wm_gui_win_t *g = &wm_gui_wins[i];
            if (!g->used)
            {
                rec->state = 0;
                rec->w = rec->h = rec->cpp = 0;
                rec->owner_pid = rec->owner_tty = 0;
                rec->dirty_generation = 0;
                rec->bbox_x = rec->bbox_y = rec->bbox_w = rec->bbox_h = 0;
                continue;
            }
            //Разделяемый слот: Живые значения - в заголовке.
            //WIN_SCAN зовет WM - окно слота замаплено в его каталоге, освежаем зеркало из заголовка
            if (g->shared && wm_gui_sh_mapped(i))
            {
                wm_gui_sh_refresh(g, i);
            }
            rec->state = 1;
            rec->w   = g->w;
            rec->h   = g->h;
            rec->cpp = g->cpp;
            rec->owner_pid = g->owner_pid;
            rec->owner_tty = g->owner_tty;
            rec->dirty_generation = g->dirty_generation;
            if (g->dirty_any)
            {
                rec->bbox_x = g->bbox_x0;
                rec->bbox_y = g->bbox_y0;
                rec->bbox_w = g->bbox_x1 - g->bbox_x0 + 1;
                rec->bbox_h = g->bbox_y1 - g->bbox_y0 + 1;
            }
            else
            {
                rec->bbox_x = rec->bbox_y = rec->bbox_w = rec->bbox_h = 0;
            }
        }
        a->count = WM_GUI_MAX;
        if (a->reset_bbox)
        {
            //Поглотить прямоугольники перерисовки всех открытых слотов (копия сводки уже снята выше).
            //У разделяемых слотов bbox живет и в заголовке - гасим его
            for (uint32_t i = 0; i < WM_GUI_MAX; i++)
            {
                if (!wm_gui_wins[i].used) continue;
                wm_gui_wins[i].dirty_any = false;
                if (wm_gui_wins[i].shared && wm_gui_sh_mapped(i))
                {
                    wm_gui_shdr_t *sh = wm_gui_shdr(i);
                    if (sh->magic == WM_GUI_SH_MAGIC)
                    {
                        sh->bbox_w = 0;
                        sh->bbox_h = 0;
                    }
                }
            }
        }
        r->eax = WM_OK;
        return;
    }

    case WM_OP_FB_MAP:
    {
        //Прямой LFB: Видеопамять текущего режима в каталог WM.
        //Страницы не выделяются и никуда не копируются - строятся только PTE.
        //WM становится единственным, кто пишет в LFB из Ring 3
        //(остальным процессам прямые fb-сисколлы запрещены делегированным режимом).
        //Повторный вызов (смена разрешения) переотображает окно под новые параметры
        if (!uarg || size < sizeof(wm_fb_map_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_fb_map_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_fb_map_arg_t *a = (wm_fb_map_arg_t *)uarg;
        a->va = 0;
        gr_mode_info_t m;
        uint32_t cpp = wm_gui_fb_mode(&m);
        if (cpp == 0 || m.lfb == 0)
        {
            r->eax = (uint32_t)WM_ERR_STATE;   //графика недоступна
            return;
        }
        uint32_t pitch = (m.pitch != 0) ? m.pitch : m.xres * cpp;
        //LFB может быть невыровнен на страницу:
        //Окно VA строится от выровненной физической базы, сдвиг возвращается клиенту в va
        uint32_t phys = m.lfb & ~(PAGE_SIZE - 1);
        uint32_t off  = m.lfb & (PAGE_SIZE - 1);
        uint32_t need = (off + pitch * m.yres + PAGE_SIZE - 1) / PAGE_SIZE;

        //Отображение прошлого режима:
        //PTE снимаем (WM текущ - invlpg внутри vmm_unmap_page, слот VA один на всю систему)
        if (wm_fb_pages > 0)
        {
            for (uint32_t i = 0; i < wm_fb_pages; i++)
            {
                vmm_unmap_page(current_task->page_dir,
                               WM_FB_VA_BASE + i * PAGE_SIZE);
            }
            wm_fb_pages = 0;
        }

        uint32_t flags = PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
        for (uint32_t i = 0; i < need; i++)
        {
            vmm_map_page(current_task->page_dir,
                         WM_FB_VA_BASE + i * PAGE_SIZE,
                         phys + i * PAGE_SIZE, flags);
            if (vmm_get_phys_addr(current_task->page_dir,
                                  WM_FB_VA_BASE + i * PAGE_SIZE) !=
                    ((phys + i * PAGE_SIZE) & 0xFFFFF000))
            {
                //Не хватило страницы под таблицу PTE - откат.
                //Половина окна не оставляется:
                //Без полного окна WM мог бы писать в чужую память под видом нижних строк экрана
                for (uint32_t j = 0; j <= i; j++)
                {
                    vmm_unmap_page(current_task->page_dir,
                                   WM_FB_VA_BASE + j * PAGE_SIZE);
                }
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
        }
        wm_fb_pages = need;

        a->va    = WM_FB_VA_BASE + off;
        a->pitch = pitch;
        a->w     = m.xres;
        a->h     = m.yres;
        a->cpp   = cpp;
        com_puts("[WM] fb mapped, va=");
        com_puthex(a->va);
        com_puts(" pitch=");
        com_puthex(pitch);
        com_puts(" pages=");
        com_puthex(need);
        com_puts("\n");
        r->eax = WM_OK;
        return;
    }

    case WM_OP_MOUSE_MAP:
    {
        //Разделяемая мышь:
        //Страница состояния курсора в каталог WM.
        //Писатель - ядро (тик таймера после опроса mouse.drv в schedule()),
        //WM читает x/y/buttons без syscall. Страница одна на систему:
        //выделяется при первом вызове и паркуется навсегда (4 КБ).
        //Повторный вызов удостоверяется, что окно отображено
        //в каталоге текущего WM (после UNREGISTER/смены WM окно снято, физическая страница та же)
        if (!uarg || size < sizeof(wm_mouse_map_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_mouse_map_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_mouse_map_arg_t *a = (wm_mouse_map_arg_t *)uarg;
        a->sh_va = 0;

        gr_mode_info_t m;
        uint32_t cpp = wm_gui_fb_mode(&m);
        if (cpp == 0)
        {
            r->eax = (uint32_t)WM_ERR_STATE;   //графика недоступна
            return;
        }

        bool fresh = false;
        if (wm_mouse_sh_phys == 0)
        {
            uint32_t phys = (uint32_t)(uintptr_t)pmm_alloc_pages(1);
            if (!phys)
            {
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
            //Каркас заголовка: состояние публикует первый тик (schedule),
            //device_count = 0 - WM до публикации идет фолбэком SYS_MOUSE_POLL
            wm_mouse_shdr_t *h = (wm_mouse_shdr_t *)(uintptr_t)phys;
            memset(h, 0, sizeof(*h));
            h->magic = WM_MOUSE_SH_MAGIC;
            h->scr_w = m.xres;
            h->scr_h = m.yres;
            //Точка публикации: адрес последним - IRQ-публикация увидит
            //готовый заголовок
            wm_mouse_sh_phys = phys;
            fresh = true;
        }

        //Окно Ring 3 без PAGE_WRITE: единственный писатель - ядро
        if (vmm_get_phys_addr(current_task->page_dir, WM_MOUSE_SH_VA_BASE) !=
                (wm_mouse_sh_phys & ~(PAGE_SIZE - 1)))
        {
            //Устаревшее отображение (повторный вызов после UNREGISTER того же
            //WM): Снимаем - WM текущ, invlpg внутри vmm_unmap_page
            if (vmm_get_phys_addr(current_task->page_dir, WM_MOUSE_SH_VA_BASE) != 0)
            {
                vmm_unmap_page(current_task->page_dir, WM_MOUSE_SH_VA_BASE);
            }
            vmm_map_page(current_task->page_dir, WM_MOUSE_SH_VA_BASE,
                         wm_mouse_sh_phys, PAGE_PRESENT | PAGE_USER);
            if (vmm_get_phys_addr(current_task->page_dir, WM_MOUSE_SH_VA_BASE) !=
                    (wm_mouse_sh_phys & ~(PAGE_SIZE - 1)))
            {
                //Не хватило страницы под таблицу PTE.
                //Свежевыделенную физическую страницу возвращаем
                if (fresh)
                {
                    pmm_free_pages((void *)(uintptr_t)wm_mouse_sh_phys, 1);
                    wm_mouse_sh_phys = 0;
                }
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
        }

        a->sh_va = WM_MOUSE_SH_VA_BASE;
        a->scr_w = m.xres;
        a->scr_h = m.yres;
        com_puts("[WM] mouse mapped, phys=");
        com_puthex(wm_mouse_sh_phys);
        com_puts("\n");
        r->eax = WM_OK;
        return;
    }

    case WM_OP_KBD_MAP:
    {
        //Разделяемая клавиатура WM:
        //Страница-зеркало очереди клавиатуры tty самого WM в каталог WM.
        //Писатель - ядро (каждое изменение очереди: Перекачка, хоткеи, чтение WM'ом),
        //WM читает press_count без syscall и зовет SYS_KBD_HIT только при press_count != 0.
        //Страница одна на систему:
        //Выделяется при первом вызове и паркуется навсегда (4 КБ).
        //Повторный вызов удостоверяется, что окно отображено в каталоге текущего WM
        //(после UNREGISTER/смены WM окно снято, физическая страница та же)
        if (!wm_reg.registered || !current_task ||
                wm_reg.owner_pid != current_task->pid)
        {
            r->eax = (uint32_t)WM_ERR_PERM;
            return;
        }
        if (!uarg || size < sizeof(wm_kbd_map_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_kbd_map_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_kbd_map_arg_t *a = (wm_kbd_map_arg_t *)uarg;
        a->sh_va = 0;

        bool fresh = false;
        if (wm_kbd_sh_phys == 0)
        {
            uint32_t phys = (uint32_t)(uintptr_t)pmm_alloc_pages(1);
            if (!phys)
            {
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
            wm_kbd_shdr_t *h = (wm_kbd_shdr_t *)(uintptr_t)phys;
            memset(h, 0, sizeof(*h));
            h->magic = WM_KBD_SH_MAGIC;
            //Снимок очереди публикует первый notify после отображения
            wm_kbd_sh_phys = phys;
            fresh = true;
        }

        //Окно Ring 3 без PAGE_WRITE: Единственный писатель - ядро
        if (vmm_get_phys_addr(current_task->page_dir, WM_KBD_SH_VA_BASE) !=
                (wm_kbd_sh_phys & ~(PAGE_SIZE - 1)))
        {
            if (vmm_get_phys_addr(current_task->page_dir, WM_KBD_SH_VA_BASE) != 0)
            {
                vmm_unmap_page(current_task->page_dir, WM_KBD_SH_VA_BASE);
            }
            vmm_map_page(current_task->page_dir, WM_KBD_SH_VA_BASE,
                         wm_kbd_sh_phys, PAGE_PRESENT | PAGE_USER);
            if (vmm_get_phys_addr(current_task->page_dir, WM_KBD_SH_VA_BASE) !=
                    (wm_kbd_sh_phys & ~(PAGE_SIZE - 1)))
            {
                if (fresh)
                {
                    pmm_free_pages((void *)(uintptr_t)wm_kbd_sh_phys, 1);
                    wm_kbd_sh_phys = 0;
                }
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
        }

        wm_kbd_sh_notify(&tty_terminals[wm_reg.owner_tty]);
        a->sh_va = WM_KBD_SH_VA_BASE;
        r->eax = WM_OK;
        return;
    }

    case WM_OP_STATE_MAP:
    {
        //Сводка множества GUI-слотов без syscall:
        //Страница-зеркало структурного состояния слотов
        //(открыт/закрыт, геометрия, владелец, режим канваса) + поколение.
        //Ядро обновляет ее при каждом изменении слота, WM опрашивает страницу каждый
        //проход и зовет WIN_SCAN только при смене поколения.
        //Страница одна на систему - выделяется при первом вызове и паркуется навсегда (4 КБ).
        //Повторный вызов переотображает под текущего WM
        if (!wm_reg.registered || !current_task ||
                wm_reg.owner_pid != current_task->pid)
        {
            r->eax = (uint32_t)WM_ERR_PERM;
            return;
        }
        if (!uarg || size < sizeof(wm_state_map_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_state_map_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_state_map_arg_t *a = (wm_state_map_arg_t *)uarg;
        a->sh_va = 0;

        bool fresh = false;
        if (wm_state_sh_phys == 0)
        {
            uint32_t phys = (uint32_t)(uintptr_t)pmm_alloc_pages(1);
            if (!phys)
            {
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
            wm_state_shdr_t *h = (wm_state_shdr_t *)(uintptr_t)phys;
            memset(h, 0, sizeof(*h));
            h->magic = WM_STATE_SH_MAGIC;
            wm_state_sh_phys = phys;
            fresh = true;
        }

        //Окно Ring 3 без PAGE_WRITE: Единственный писатель - ядро
        if (vmm_get_phys_addr(current_task->page_dir, WM_STATE_SH_VA_BASE) !=
                (wm_state_sh_phys & ~(PAGE_SIZE - 1)))
        {
            if (vmm_get_phys_addr(current_task->page_dir, WM_STATE_SH_VA_BASE) != 0)
            {
                vmm_unmap_page(current_task->page_dir, WM_STATE_SH_VA_BASE);
            }
            vmm_map_page(current_task->page_dir, WM_STATE_SH_VA_BASE,
                         wm_state_sh_phys, PAGE_PRESENT | PAGE_USER);
            if (vmm_get_phys_addr(current_task->page_dir, WM_STATE_SH_VA_BASE) !=
                    (wm_state_sh_phys & ~(PAGE_SIZE - 1)))
            {
                if (fresh)
                {
                    pmm_free_pages((void *)(uintptr_t)wm_state_sh_phys, 1);
                    wm_state_sh_phys = 0;
                }
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
        }

        //Первый снимок множества слотов
        wm_state_sh_publish();
        a->sh_va = WM_STATE_SH_VA_BASE;
        r->eax = WM_OK;
        return;
    }

    default:
        r->eax = (uint32_t)WM_ERR_BADARG;
        return;
    }
}

//=== SYS_PROC ===

void systemcall_proc(struct regs *r)
{
    uint32_t op   = r->ebx;
    void    *uarg = (void *)r->ecx;
    uint32_t size = r->edx;

    if (!current_task)
    {
        r->eax = (uint32_t)WM_ERR_PERM;
        return;
    }
    //Unix DAC: Операции над процессами - только залогиненным задачам
    if (current_task->uid == UID_NOBODY)
    {
        r->eax = (uint32_t)WM_ERR_PERM;
        return;
    }

    switch (op)
    {
    case PROC_OP_LIST:
    {
        if (!uarg || size < sizeof(proc_list_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(proc_list_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        proc_list_arg_t *a = (proc_list_arg_t *)uarg;
        if (!a->entries || a->max_entries == 0 ||
                !drv_user_check_ptr((uint32_t)a->entries,
                                    a->max_entries * sizeof(wm_proc_info_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        uint32_t written = 0;
        if (ready_queue)
        {

            uint32_t ring_efl;
            TASK_RING_SAVE(ring_efl);
            task_t *start = ready_queue;
            task_t *t = start;
            do
            {
                if (wm_proc_visible(current_task, t) && written < a->max_entries)
                {
                    wm_fill_proc_info(t, &a->entries[written]);
                    written++;
                }
                t = t->next;
            }
            while (t != start);
            TASK_RING_RESTORE(ring_efl);
        }
        a->written = written;
        r->eax = WM_OK;
        return;
    }

    case PROC_OP_INFO:
    {
        if (!uarg || size < sizeof(wm_proc_info_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_proc_info_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        wm_proc_info_t *a = (wm_proc_info_t *)uarg;
        task_t *t = wm_find_task(a->pid);
        if (!t || !wm_proc_visible(current_task, t))
        {
            r->eax = (uint32_t)WM_ERR_PERM;
            return;
        }
        wm_fill_proc_info(t, a);
        r->eax = WM_OK;
        return;
    }

    case PROC_OP_KILL:
    {
        if (!uarg || size < sizeof(proc_pid_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(proc_pid_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        proc_pid_arg_t *a = (proc_pid_arg_t *)uarg;
        task_t *t = wm_find_task(a->pid);
        if (!t || !wm_proc_visible(current_task, t))
        {
            r->eax = (uint32_t)WM_ERR_PERM;
            return;
        }
        if (t == current_task)
        {
            //Самоубийство = обычный SYS_EXIT
            task_mark_dead(current_task);
            current_task->esp = 0;
            schedule(r);
            for(;;);
        }
        wm_user_kill_task(t);
        r->eax = WM_OK;
        return;
    }

    case PROC_OP_KILLTREE:
    {
        if (!uarg || size < sizeof(proc_pid_arg_t) ||
                !drv_user_check_ptr((uint32_t)uarg, sizeof(proc_pid_arg_t)))
        {
            r->eax = (uint32_t)WM_ERR_BADARG;
            return;
        }
        proc_pid_arg_t *a = (proc_pid_arg_t *)uarg;
        task_t *root = wm_find_task(a->pid);
        if (!root || !wm_proc_visible(current_task, root))
        {
            r->eax = (uint32_t)WM_ERR_PERM;
            return;
        }
        //Собираем дерево потомков по ppid (фикспойнт по кольцу):
        //Список pid до 64 - в окнах больше не живет
        #define WM_TREE_MAX 64
        uint32_t pids[WM_TREE_MAX];
        uint32_t count = 0;
        bool kill_self = false;
        if (root->pid != 0 && root->type != TASK_DRIVER)
        {
            pids[count++] = root->pid;
        }
        bool grew = true;
        while (grew && count < WM_TREE_MAX)
        {
            grew = false;
            if (!ready_queue) break;
            //killtree строит дерево по живому кольцу
            uint32_t ring_efl;
            TASK_RING_SAVE(ring_efl);
            task_t *start = ready_queue;
            task_t *t = start;
            do
            {
                if (t->pid == 0 || t->type == TASK_DRIVER) { t = t->next; continue; }
                bool is_child = false;
                for (uint32_t i = 0; i < count; i++)
                {
                    if (t->ppid == pids[i]) { is_child = true; break; }
                }
                if (is_child)
                {
                    bool already = false;
                    for (uint32_t i = 0; i < count; i++)
                    {
                        if (pids[i] == t->pid) { already = true; break; }
                    }
                    if (!already && count < WM_TREE_MAX)
                    {
                        pids[count++] = t->pid;
                        grew = true;
                    }
                }
                t = t->next;
            }
            while (t != start);
            TASK_RING_RESTORE(ring_efl);
        }
        for (uint32_t i = 0; i < count; i++)
        {
            task_t *t = wm_find_task(pids[i]);
            if (!t || t->pid == 0 || t->type == TASK_DRIVER) continue;
            if (t == current_task) { kill_self = true; continue; }
            wm_user_kill_task(t);
        }
        if (kill_self)
        {
            task_mark_dead(current_task);
            current_task->esp = 0;
            schedule(r);
            for(;;);
        }
        r->eax = WM_OK;
        return;
    }

    default:
        r->eax = (uint32_t)WM_ERR_BADARG;
        return;
    }
}
