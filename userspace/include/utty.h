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

#endif
