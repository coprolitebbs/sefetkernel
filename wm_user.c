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
typedef struct
{
    bool     used;
    uint32_t owner_pid;
    uint32_t owner_tty;            //tty клиента (для маршрутизации фокуса клавиатуры)
    uint32_t w, h;                 //размер контента в пикселях
    uint32_t cpp;                  //байт на пиксель (native формат экрана)
    uint8_t *pix;                  //буфер w*h*cpp (kernel heap)
    uint32_t dirty_generation;     //растет при каждом WIN_PUT
    bool     dirty_any;
    uint32_t bbox_x0, bbox_y0, bbox_x1, bbox_y1;   //включительно
    char     title[32];
    uint32_t ev[WM_GUI_EV_RING];   //кольцо событий окна
    uint32_t ev_head, ev_tail;     //head - позиция записи, tail - чтения
} wm_gui_win_t;

static wm_gui_win_t wm_gui_wins[WM_GUI_MAX];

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

//Освободить слот (pix в kernel heap, kfree со спинлоком - безопасно из cleanup_tasks)
static void wm_gui_reset(uint32_t idx)
{
    wm_gui_win_t *g = &wm_gui_wins[idx];
    if (g->pix)
    {
        kfree(g->pix);
        g->pix = NULL;
    }
    memset(g, 0, sizeof(*g));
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

//Отметить регион контента измененным (bbox объединяется, поколение растет)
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

//Залить буфер слота цветом лица PANEL (0xC6C6C6, как у ugui-окон) в native формате экрана.
//Клиент выкладывает контент не мгновенно после открытия/ресайза
//слота, а WM композитит сразу - вместо мусора клиент видит ровное серое лицо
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

void wm_user_init(void)
{
    memset(&wm_reg, 0, sizeof(wm_reg));
    for (uint32_t i = 0; i < WM_GUI_MAX; i++)
    {
        memset(&wm_gui_wins[i], 0, sizeof(wm_gui_wins[i]));
    }
    wm_hotkey_count = 0;
}

//Делегированный режим: Экран принадлежит процессу-WM.
//Пока WM не зарегистрирован, экран свободен (glogin, setbg, dscr, skelapp и т.д.);
//после регистрации рисовать может только процесс-WM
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
    }
    __asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(efl) : "memory");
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

//=== Утилиты процессов ===

//Поиск задачи по pid в кольце ready_queue (NULL - нет такой/она уже убирается)
static task_t *wm_find_task(uint32_t pid)
{
    if (pid == 0 || !ready_queue) return NULL;
    task_t *start = ready_queue;
    task_t *t = start;
    do
    {
        if (t->pid == pid) return t;
        t = t->next;
    }
    while (t != start);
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
    t->state = TASK_TERMINATED;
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
        //Делегированный режим:
        //Экран рисует WM.
        //Все слоты помечаем изменёнными - WM заберет сетки при первом проходе
        for (int i = 0; i < TTY_TERMINALS_COUNT; i++)
        {
            tty_mark_dirty_all(&tty_terminals[i]);
        }
        kbd_focus_tty = 0;
        kconsole_set_delegated(true);
        com_puts("[WM] registered, pid=");
        com_puthex(wm_reg.owner_pid);
        com_puts("\n");
        r->eax = WM_OK;
        return;
    }

    //=== GUI-слоты: клиентские операции ===
    //WIN_OPEN/CLOSE/PUT/QUERY/GET_EVENTS - любому залогиненному клиенту;
    //WIN_GET (15) и WIN_PUSH_EVENTS (17) лежат внутри диапазона 12..18, но
    //предназначены только WM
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
                    !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_open_arg_t)))
            {
                r->eax = (uint32_t)WM_ERR_BADARG;
                return;
            }
            wm_win_open_arg_t *a = (wm_win_open_arg_t *)uarg;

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
            uint8_t *buf = (uint8_t *)kmalloc(a->w * a->h * cpp);
            if (!buf)
            {
                r->eax = (uint32_t)WM_ERR_NOMEM;
                return;
            }
            wm_gui_fill_face(buf, a->w, a->h, cpp);
            wm_gui_win_t *g = &wm_gui_wins[slot];
            memset(g, 0, sizeof(*g));
            g->used      = true;
            g->owner_pid = current_task->pid;
            g->owner_tty = (current_task->tty_id < TTY_TERMINALS_COUNT)
                           ? current_task->tty_id : 0;
            g->w   = a->w;
            g->h   = a->h;
            g->cpp = cpp;
            g->pix = buf;
            g->dirty_generation = 1;
            g->bbox_x0 = 0;
            g->bbox_y0 = 0;
            g->bbox_x1 = a->w - 1;
            g->bbox_y1 = a->h - 1;
            g->dirty_any = true;
            //Заголовок титлбара от клиента, иначе имя процесса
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
            com_puts("[WM] gui slot opened, id=");
            com_puthex(a->win_id);
            com_puts(" pid=");
            com_puthex(g->owner_pid);
            com_puts("\n");
            r->eax = WM_OK;
            return;
        }

        case WM_OP_WIN_QUERY:
        {
            if (!uarg || size < sizeof(wm_win_info_arg_t) ||
                    !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_win_info_arg_t)))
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
            if (a->reset_bbox) g->dirty_any = false;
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
            for (uint32_t rr = 0; rr < a->h; rr++)
            {
                const uint8_t *srow = (const uint8_t *)a->pix
                                      + (size_t)(a->y + rr) * a->pitch + sx;
                if (!drv_user_check_ptr((uint32_t)srow, rowbytes))
                {
                    r->eax = (uint32_t)WM_ERR_BADARG;
                    return;
                }
                memcpy(g->pix + ((size_t)(a->y + rr) * g->w + a->x) * g->cpp,
                       srow, rowbytes);
            }
            wm_gui_mark(g, a->x, a->y, a->w, a->h);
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
        //хоткеи сбрасываются, экран возвращается ядру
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
        if (!tty_wm_open_slot_sized(slot, a->cols, a->rows))
        {
            r->eax = (uint32_t)WM_ERR_NOMEM;
            return;
        }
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
            task_t *start = ready_queue;
            task_t *t = start;
            do
            {
                if (t->tty_id == slot && t->pid != 0 &&
                        t->state != TASK_TERMINATED)
                {
                    r->eax = (uint32_t)WM_ERR_BUSY;
                    return;
                }
                t = t->next;
            }
            while (t != start);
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
                !drv_user_check_ptr((uint32_t)uarg, sizeof(wm_tty_info_t)))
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
        //tty_id ребенку проставляем до его первого запуска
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
        //Построчная копия в буфер WM:
        //Каждая строка приемника обязана быть замаплена у WM (page fault в ядре недопустим).
        //В приемнике учитывается y региона: Cтрока региона rr лежит
        //в строке буфера WM (a->y + rr)
        uint32_t rowbytes = a->w * g->cpp;
        uint32_t sx = a->x * g->cpp;
        for (uint32_t rr = 0; rr < a->h; rr++)
        {
            const uint8_t *srow = g->pix + ((size_t)(a->y + rr) * g->w + a->x) * g->cpp;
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
        r->eax = WM_OK;
        return;
    }

    case WM_OP_WIN_SCAN:
    {
        //Сводка всех GUI-слотов одним вызовом: WM опрашивает 8 слотов
        //одним сисколлом вместо восьми WIN_QUERY за проход главного цикла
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
            //Поглотить прямоугольники перерисовки всех открытых слотов
            //(копия сводки уже снята выше)
            for (uint32_t i = 0; i < WM_GUI_MAX; i++)
            {
                if (wm_gui_wins[i].used) wm_gui_wins[i].dirty_any = false;
            }
        }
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
            current_task->state = TASK_TERMINATED;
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
            current_task->state = TASK_TERMINATED;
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
