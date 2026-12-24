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

//utty.c — библиотека оконного менеджера (Ring 3): обертки SYS_WM_IOCTL.

#include "../include/utty.h"
#include "../include/ustd.h"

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

int utty_tty_spawn(uint32_t tty_id, const char *path, const char *cmdline)
{
    wm_spawn_arg_t arg;
    arg.tty_id  = tty_id;
    arg.path    = path;
    arg.cmdline = cmdline;
    return utty_ioctl(WM_OP_TTY_SPAWN, &arg, sizeof(arg));
}
