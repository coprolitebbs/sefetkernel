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

//utty.c - библиотека оконного менеджера (Ring 3): обертки SYS_WM_IOCTL.

#include "../include/utty.h"
#include "../include/ustd.h"
#include "../../include-kernel/lib.h"     //memcpy/memset (реализация в umemory.c)

//eax = SYS_WM_IOCTL, ebx = op, ecx = uarg, edx = uarg_size -> eax = WM_OK / WM_ERR_*
static int utty_ioctl(uint32_t op, const void *uarg, uint32_t size)
{
    int ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(SYS_WM_IOCTL), "b"(op), "c"(uarg), "d"(size)
                         : "memory");
    return ret;
}

int utty_register(void)
{
    return utty_ioctl(WM_OP_REGISTER, NULL, 0);
}

int utty_wm_active(void)
{
    //QUERY доступен всем и ошибок не возвращает: eax = 1 (WM активен) / 0 (нет)
    return (utty_ioctl(WM_OP_QUERY, NULL, 0) == 1) ? 1 : 0;
}

int utty_unregister(void)
{
    return utty_ioctl(WM_OP_UNREGISTER, NULL, 0);
}

int utty_tty_open(uint32_t tty_id)
{
    return utty_tty_open_sized(tty_id, 0, 0);
}

int utty_tty_open_sized(uint32_t tty_id, uint32_t cols, uint32_t rows)
{
    wm_tty_arg_t arg;
    arg.tty_id = tty_id;
    arg.cols   = cols;
    arg.rows   = rows;
    return utty_ioctl(WM_OP_TTY_OPEN, &arg, sizeof(arg));
}

int utty_tty_close(uint32_t tty_id)
{
    wm_tty_arg_t arg;
    arg.tty_id = tty_id;
    return utty_ioctl(WM_OP_TTY_CLOSE, &arg, sizeof(arg));
}

int utty_tty_set_focus(uint32_t tty_id)
{
    wm_tty_arg_t arg;
    arg.tty_id = tty_id;
    return utty_ioctl(WM_OP_TTY_SET_FOCUS, &arg, sizeof(arg));
}

int utty_hotkey_set(const uint32_t *events, uint32_t count)
{
    wm_hotkey_arg_t arg;
    arg.count = count;
    for (uint32_t i = 0; i < WM_HOTKEY_MAX; i++)
    {
        arg.events[i] = (events && i < count) ? events[i] : 0;
    }
    return utty_ioctl(WM_OP_HOTKEY_SET, &arg, sizeof(arg));
}

int utty_tty_blit(uint32_t tty_id, uint32_t row, uint32_t col,
                  uint32_t rows, uint32_t cols,
                  uint32_t x, uint32_t y, uint32_t fill_color)
{
    wm_blit_arg_t arg;
    arg.tty_id     = tty_id;
    arg.row        = row;
    arg.col        = col;
    arg.rows       = rows;
    arg.cols       = cols;
    arg.x          = x;
    arg.y          = y;
    arg.fill_color = fill_color;
    return utty_ioctl(WM_OP_TTY_BLIT, &arg, sizeof(arg));
}

int utty_tty_query(uint32_t tty_id, uint32_t reset_bbox, wm_tty_info_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->tty_id     = tty_id;
    out->reset_bbox = reset_bbox;
    return utty_ioctl(WM_OP_TTY_QUERY, out, sizeof(*out));
}

int utty_tty_get_cells(uint32_t tty_id, uint32_t row, uint32_t col,
                       uint32_t rows, uint32_t cols,
                       wm_cell_t *cells, uint32_t max_cells)
{
    wm_cells_arg_t arg;
    arg.tty_id    = tty_id;
    arg.row       = row;
    arg.col       = col;
    arg.rows      = rows;
    arg.cols      = cols;
    arg.cells     = cells;
    arg.max_cells = max_cells;
    return utty_ioctl(WM_OP_TTY_GET_CELLS, &arg, sizeof(arg));
}

//=== Разделяемая сетка терминала ===

//Заголовок сетки слота: NULL - разделяемой сетки нет / магия не сошлась
const wm_tty_shdr_t *utty_tty_shdr(uint32_t sh_va)
{
    if (!sh_va) return NULL;
    const wm_tty_shdr_t *h = (const wm_tty_shdr_t *)(uintptr_t)sh_va;
    return (h->magic == WM_TTY_SH_MAGIC) ? h : NULL;
}

//Ячейки сетки (страница заголовка + канвас ячеек)
const wm_cell_t *utty_tty_sh_cells(uint32_t sh_va)
{
    if (!sh_va) return NULL;
    return (const wm_cell_t *)(uintptr_t)(sh_va + WM_TTY_SH_PAGE);
}

int utty_tty_spawn(uint32_t tty_id, const char *path, const char *cmdline)
{
    wm_spawn_arg_t arg;
    arg.tty_id  = tty_id;
    arg.path    = path;
    arg.cmdline = cmdline;
    return utty_ioctl(WM_OP_TTY_SPAWN, &arg, sizeof(arg));
}

//=== GUI-слоты: Канал канвасов "клиент -> WM" ===

//Базы разделяемых окон слотов этой задачи (0 = ядерный буфер / слот не открыт).
//Заполняются utty_win_open, гасятся utty_win_close,
//после смерти владельца слот закрывается ядром, и живость контролируется через magic заголовка
static uint32_t utty_sh_vas[WM_GUI_MAX + 1];

int utty_win_open(uint32_t w, uint32_t h, const char *title,
                  uint32_t *win_id, uint32_t *cpp)
{
    wm_win_open_arg_t arg;
    arg.w      = w;
    arg.h      = h;
    arg.title  = title;
    arg.want_sh = 1;               //разделяемый канвас (фаза А)
    arg.win_id = 0;
    arg.cpp    = 0;
    arg.sh_va  = 0;
    int ret = utty_ioctl(WM_OP_WIN_OPEN, &arg, sizeof(arg));
    if (ret == WM_OK)
    {
        if (win_id) *win_id = arg.win_id;
        if (cpp)    *cpp    = arg.cpp;
        if (arg.win_id >= 1 && arg.win_id <= WM_GUI_MAX)
        {
            utty_sh_vas[arg.win_id] = arg.sh_va;
        }
    }
    return ret;
}

int utty_win_close(uint32_t win_id)
{
    if (win_id >= 1 && win_id <= WM_GUI_MAX)
    {
        utty_sh_vas[win_id] = 0;
    }
    wm_win_pix_arg_t arg;
    arg.win_id = win_id;
    arg.x = arg.y = arg.w = arg.h = arg.pitch = 0;
    arg.pix = NULL;
    return utty_ioctl(WM_OP_WIN_CLOSE, &arg, sizeof(arg));
}

int utty_win_put(uint32_t win_id, uint32_t x, uint32_t y,
                 uint32_t w, uint32_t h, uint32_t pitch, const void *pix)
{
    //Разделяемый канвас:
    //Копируем регион в свою отображенную копию и взводим bbox/версию в заголовке сами -
    //ядро пиксели не видит (0 syscall).
    if (win_id >= 1 && win_id <= WM_GUI_MAX && utty_sh_vas[win_id] != 0)
    {
        wm_gui_shdr_t *sh = (wm_gui_shdr_t *)utty_sh_vas[win_id];
        if (sh->magic == WM_GUI_SH_MAGIC && sh->cpp != 0 &&
                sh->w != 0 && sh->h != 0)
        {
            uint32_t cw = w, ch = h, cx = x, cy = y;
            if (cx >= sh->w || cy >= sh->h) return WM_ERR_BADARG;
            if (cx + cw > sh->w) cw = sh->w - cx;
            if (cy + ch > sh->h) ch = sh->h - cy;
            if (cw == 0 || ch == 0 || pitch < w * sh->cpp) return WM_ERR_BADARG;

            uint8_t *dst = (uint8_t *)(utty_sh_vas[win_id] + WM_GUI_SH_CANVAS_OFF);
            uint32_t rowbytes = cw * sh->cpp;
            uint32_t sx = cx * sh->cpp;
            const uint8_t *s = (const uint8_t *)pix;
            for (uint32_t rr = 0; rr < ch; rr++)
            {
                memcpy(dst + (size_t)(cy + rr) * sh->w * sh->cpp + sx,
                       s + (size_t)(y + rr) * pitch + sx,
                       rowbytes);
            }
            utty_sh_mark(utty_sh_vas[win_id], cx, cy, cw, ch);
            return WM_OK;
        }
        utty_sh_vas[win_id] = 0;
    }

    wm_win_pix_arg_t arg;
    arg.win_id = win_id;
    arg.x = x;
    arg.y = y;
    arg.w = w;
    arg.h = h;
    arg.pitch = pitch;
    arg.pix = (void *)pix;
    return utty_ioctl(WM_OP_WIN_PUT, &arg, sizeof(arg));
}

int utty_win_get(uint32_t win_id, uint32_t x, uint32_t y,
                 uint32_t w, uint32_t h, uint32_t pitch, void *pix)
{
    wm_win_pix_arg_t arg;
    arg.win_id = win_id;
    arg.x = x;
    arg.y = y;
    arg.w = w;
    arg.h = h;
    arg.pitch = pitch;
    arg.pix = pix;
    return utty_ioctl(WM_OP_WIN_GET, &arg, sizeof(arg));
}

int utty_win_query(uint32_t win_id, uint32_t reset_bbox, wm_win_info_arg_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->win_id     = win_id;
    out->reset_bbox = reset_bbox;
    return utty_ioctl(WM_OP_WIN_QUERY, out, sizeof(*out));
}

int utty_win_push_events(uint32_t win_id, const uint32_t *events, uint32_t count)
{
    wm_win_ev_arg_t arg;
    arg.win_id = win_id;
    arg.count  = count;
    arg.max    = 0;
    arg.events = (uint32_t *)events;
    return utty_ioctl(WM_OP_WIN_PUSH_EVENTS, &arg, sizeof(arg));
}

int utty_win_get_events(uint32_t win_id, uint32_t *events, uint32_t max)
{
    //Разделяемый канвас: Читаем кольцо заголовка сами (0 syscall)
    if (win_id >= 1 && win_id <= WM_GUI_MAX && utty_sh_vas[win_id] != 0)
    {
        wm_gui_shdr_t *sh = (wm_gui_shdr_t *)utty_sh_vas[win_id];
        if (sh->magic == WM_GUI_SH_MAGIC)
        {
            uint32_t n = 0;
            while (n < max && sh->ev_tail != sh->ev_head)
            {
                events[n++] = sh->ev[sh->ev_tail];
                sh->ev_tail = (sh->ev_tail + 1) % WM_GUI_EV_RING;
            }
            return (int)n;
        }
        utty_sh_vas[win_id] = 0;
    }

    wm_win_ev_arg_t arg;
    arg.win_id = win_id;
    arg.count  = 0;
    arg.max    = max;
    arg.events = events;
    return utty_ioctl(WM_OP_WIN_GET_EVENTS, &arg, sizeof(arg));
}

int utty_win_resize(uint32_t win_id, uint32_t w, uint32_t h)
{
    wm_win_resize_arg_t arg;
    arg.win_id = win_id;
    arg.w = w;
    arg.h = h;
    return utty_ioctl(WM_OP_WIN_RESIZE, &arg, sizeof(arg));
}

int utty_win_scan(uint32_t reset_bbox, wm_win_scan_arg_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->reset_bbox = reset_bbox;
    return utty_ioctl(WM_OP_WIN_SCAN, out, sizeof(*out));
}

int utty_tty_resize(uint32_t tty_id, uint32_t cols, uint32_t rows)
{
    wm_tty_arg_t arg;
    arg.tty_id = tty_id;
    arg.cols   = cols;
    arg.rows   = rows;
    return utty_ioctl(WM_OP_TTY_RESIZE, &arg, sizeof(arg));
}

//=== Прямой LFB ===

int utty_fb_map(wm_fb_map_arg_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->va = 0;
    return utty_ioctl(WM_OP_FB_MAP, out, sizeof(*out));
}

//Разделяемая мышь: Страница состояния курсора (использует WM)
int utty_mouse_map(wm_mouse_map_arg_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->sh_va = 0;
    return utty_ioctl(WM_OP_MOUSE_MAP, out, sizeof(*out));
}

//Разделяемая клавиатура WM: Страница-зеркало очереди клавиатуры tty WM
int utty_kbd_map(wm_kbd_map_arg_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->sh_va = 0;
    return utty_ioctl(WM_OP_KBD_MAP, out, sizeof(*out));
}

//Разделяемая сводка GUI-слотов: Страница-зеркало структурного состояния
int utty_state_map(wm_state_map_arg_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->sh_va = 0;
    return utty_ioctl(WM_OP_STATE_MAP, out, sizeof(*out));
}
