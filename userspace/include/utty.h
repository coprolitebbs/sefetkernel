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

//utty.h — библиотека оконного менеджера (Ring 3):
//Обертки SYS_WM_IOCTL.
//ABI (оп-коды WM_OP_*, структуры wm_*) — в wm_ioctl_op.h.
//Все операции, кроме utty_register(), разрешены только зарегистрированному WM

#ifndef UTTY_H
#define UTTY_H

#include <stdint.h>
#include "syscall.h"
#include "wm_ioctl_op.h"

//Зарегистрировать вызывающего как оконный менеджер (делегированный режим включен).
//Требует залогиненной задачи. 0 = успех
int utty_register(void);

//Зарегистрирован ли WM (экран в делегированном режиме)?
//1 = экран захвачен WM (прямые fb-сисколлы чужим процессам запрещены ядром), 0 = свободен
int utty_wm_active(void);

//Снять регистрацию (слоты окон закрываются, экран возвращается ядру)
int utty_unregister(void);

//Открыть терминал окна. tty_id = WM_TTY_AUTO — нижний свободный слот.
//>= 0 = номер слота, < 0 = WM_ERR_*
int utty_tty_open(uint32_t tty_id);

//Открыть терминал окна с консолью заданного размера в знакоместах
//(cols/rows 0 = вся сетка CONSOLE_COLS x CONSOLE_ROWS):
//приложения окна видят эту геометрию через SYS_GET_CONSOLE_GEOMETRY.
//>= 0 = номер слота, < 0 = WM_ERR_*
int utty_tty_open_sized(uint32_t tty_id, uint32_t cols, uint32_t rows);

//Закрыть слот окна. Откажет (WM_ERR_BUSY), пока на терминале живы процессы
int utty_tty_close(uint32_t tty_id);

//Фокус ввода (слот окна или 0)
int utty_tty_set_focus(uint32_t tty_id);

//Задать таблицу глобальных хоткеев (count <= WM_HOTKEY_MAX; 0 = очистить).
//Совпавшие события ядро кладет в stdin WM (читать в TTY_KBD_RAW через u_read_scancode)
int utty_hotkey_set(const uint32_t *events, uint32_t count);

//Растеризация региона сетки терминала в пиксели экрана
int utty_tty_blit(uint32_t tty_id, uint32_t row, uint32_t col,
                  uint32_t rows, uint32_t cols,
                  uint32_t x, uint32_t y, uint32_t fill_color);

//Состояние терминала (геометрия, курсор, поколение и прямоугольник перерисовки).
//reset_bbox != 0 — сбросить прямоугольник перерисовки после чтения.
//0 = успех
int utty_tty_query(uint32_t tty_id, uint32_t reset_bbox, wm_tty_info_t *out);

//Копия ячеек сетки наружу (для собственной растеризации WM).
//>= 0 = сколько ячеек скопировано,
//< 0 = WM_ERR_*
int utty_tty_get_cells(uint32_t tty_id, uint32_t row, uint32_t col,
                       uint32_t rows, uint32_t cols,
                       wm_cell_t *cells, uint32_t max_cells);

//Запуск процесса в терминале окна. >= 0 = pid, < 0 = WM_ERR_*
int utty_tty_spawn(uint32_t tty_id, const char *path, const char *cmdline);

//=== GUI-слоты: Канал канвасов "клиент -> WM" ===
//Клиент рисует окно в собственный канвас (ugui) и выкладывает его в GUI-слот;
//chorus композирует слоты как окна. Работает только под зарегистрированным WM.

//Открыть GUI-слот (контент w x h пикселей). title - заголовок титлбара
//(NULL = имя процесса).
//На выходе win_id и cpp (байт на пиксель, native формат экрана - канвас клиента обязан совпадать с ним). 0 = успех
int utty_win_open(uint32_t w, uint32_t h, const char *title,
                  uint32_t *win_id, uint32_t *cpp);

//Закрыть GUI-слот (при смерти владельца закрывается сам). 0 = успех
int utty_win_close(uint32_t win_id);

//Выложить регион [x,y,w,h] контента из канваса (pitch в байтах) в слот.
//0 = успех
int utty_win_put(uint32_t win_id, uint32_t x, uint32_t y,
                 uint32_t w, uint32_t h, uint32_t pitch, const void *pix);

//Копия региона контента слота в буфер (использует WM). 0 = успех
int utty_win_get(uint32_t win_id, uint32_t x, uint32_t y,
                 uint32_t w, uint32_t h, uint32_t pitch, void *pix);

//Состояние GUI-слота. reset_bbox - сбросить bbox после чтения (для WM).
//0 = успех (out->state = 1, слот открыт; 0 - слота нет)
int utty_win_query(uint32_t win_id, uint32_t reset_bbox, wm_win_info_arg_t *out);

//Положить события в кольцо окна (использует WM). >= 0 = сколько положено
int utty_win_push_events(uint32_t win_id, const uint32_t *events, uint32_t count);

//Прочитать события окна. >= 0 = сколько прочитано
int utty_win_get_events(uint32_t win_id, uint32_t *events, uint32_t max);

//Изменить размер контента GUI-слота (использует WM; клиент узнает размер
//через utty_win_query). 0 = успех
int utty_win_resize(uint32_t win_id, uint32_t w, uint32_t h);

//Сводка всех GUI-слотов одним вызовом (использует WM).
//out->win[i] - слот win_id = i + 1 (state = 0 - слота нет).
//reset_bbox != 0 - поглотить bbox всех открытых слотов после чтения.
//0 = успех
int utty_win_scan(uint32_t reset_bbox, wm_win_scan_arg_t *out);

//Изменить размер консоли терминала окна в знакоместах (использует WM;
//матрица всегда CONSOLE_COLS x CONSOLE_ROWS - меняется видимый размер).
//0 = успех
int utty_tty_resize(uint32_t tty_id, uint32_t cols, uint32_t rows);

//Упаковка/распаковка событий окна (см. wm_ioctl_op.h)
static inline uint32_t utty_win_ev_mouse(int32_t x, int32_t y, uint32_t buttons)
{
    int32_t px = x + WM_GUI_EV_X_OFF;
    int32_t py = y + WM_GUI_EV_X_OFF;
    if (px < 0) px = 0;
    if (px > (int32_t)WM_GUI_EV_COORD_MASK) px = (int32_t)WM_GUI_EV_COORD_MASK;
    if (py < 0) py = 0;
    if (py > (int32_t)WM_GUI_EV_COORD_MASK) py = (int32_t)WM_GUI_EV_COORD_MASK;
    return WM_GUI_EV_TYPE_MOUSE |
           ((uint32_t)px & WM_GUI_EV_COORD_MASK) |
           (((uint32_t)py & WM_GUI_EV_COORD_MASK) << 10) |
           ((buttons & WM_GUI_EV_BTN_MASK) << WM_GUI_EV_BTN_SHIFT);
}

static inline uint32_t utty_win_ev_focus(int focused)
{
    return WM_GUI_EV_TYPE_FOCUS | (focused ? 1u : 0u);
}

static inline uint32_t utty_win_ev_type(uint32_t ev)
{
    return ev & WM_GUI_EV_TYPE_MASK;
}

static inline int32_t utty_win_ev_x(uint32_t ev)
{
    return (int32_t)(ev & WM_GUI_EV_COORD_MASK) - WM_GUI_EV_X_OFF;
}

static inline int32_t utty_win_ev_y(uint32_t ev)
{
    return (int32_t)((ev >> 10) & WM_GUI_EV_COORD_MASK) - WM_GUI_EV_X_OFF;
}

static inline uint32_t utty_win_ev_buttons(uint32_t ev)
{
    return (ev >> WM_GUI_EV_BTN_SHIFT) & WM_GUI_EV_BTN_MASK;
}

static inline int utty_win_ev_focus_value(uint32_t ev)
{
    return (int)(ev & 1u);
}

#endif
