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

#ifndef WM_IOCTL_OP_H
#define WM_IOCTL_OP_H

//оп-коды SYS_WM_IOCTL (ebx):
#define WM_OP_REGISTER      1    //Зарегистрировать вызывающего как WM: Делегированный режим включен.
                                 //Требует залогиненной задачи.
                                 //Повторная регистрация - WM_ERR_STATE
#define WM_OP_UNREGISTER    2    //Снять регистрацию: Все открытые слоты окон закрываются,
                                 //фокус -> 0, делегированный режим выключен
#define WM_OP_TTY_OPEN      3    //Открыть терминал окна:
                                 //uarg = wm_tty_arg_t. tty_id = WM_TTY_AUTO -
                                 //выбрать нижний свободный слот 1..N-1, иначе конкретный слот.
                                 //cols/rows - размер консоли окна в знакоместах (0 = вся сетка
                                 //CONSOLE_COLS x CONSOLE_ROWS): Приложения окна видят эту геометрию
                                 //через SYS_GET_CONSOLE_GEOMETRY, вывод/скролл ядра идут в этих границах.
                                 //Сетка выделяется лениво, состояние сбрасывается. -> eax = tty_id
#define WM_OP_TTY_CLOSE     4    //Закрыть слот окна:
                                 //uarg = wm_tty_arg_t. Ядро отказывает (WM_ERR_BUSY), пока на
                                 //терминале живы процессы - сначала killtree
#define WM_OP_TTY_SET_FOCUS 5    //Фокус ввода: uarg = wm_tty_arg_t (слот окна или 0)
#define WM_OP_HOTKEY_SET    6    //Таблица глобальных хоткеев WM: uarg = wm_hotkey_arg_t.
                                 //Совпавшее событие клавиатуры ядро кладет в ринг tty самого WM
                                 //(смысл комбинаций ядро не знает, только сравнивает packed-события)
#define WM_OP_TTY_BLIT      7    //Растеризация ячеек сетки в пиксели экрана: uarg = wm_blit_arg_t.
                                 //Ядро рисует регион [row..row+rows) x [col..col+cols) в (x,y) шрифтом
                                 //терминала, ячейки с прозрачным bg возвращают обои (clear_tile),
                                 //без обоев заливаются fill_color
#define WM_OP_TTY_QUERY     8    //Состояние терминала: uarg = wm_tty_info_t (in: tty_id, reset_bbox;
                                 //Выход: Геометрия, курсор, поколение и прямоугольник перерисовки)
#define WM_OP_TTY_GET_CELLS 9    //Копия ячеек сетки наружу: uarg = wm_cells_arg_t (для собственной
                                 //растеризации WM;
                                 //ячейка = wm_cell_t, раскладка как console_cell_t)
#define WM_OP_TTY_SPAWN     10   //Запуск процесса в терминале окна: uarg = wm_spawn_arg_t.
                                 //Дочерняя задача получает tty_id окна (обычный spawn наследует tty
                                 //спавнера - WM сидит в tty 0). -> eax = pid или WM_ERR_*
#define WM_OP_QUERY         11   //Состояние подсистемы, доступно всем процессам (и до регистрации):
                                 //eax = 1 - WM зарегистрирован, экран в делегированном режиме
                                 //(прямые fb-сисколлы чужим процессам запрещены), 0 - экран свободен

//коды возврата SYS_WM_IOCTL / SYS_PROC
#define WM_OK            0
#define WM_ERR_BADARG   -1    //плохой uarg/указатель/диапазон
#define WM_ERR_PERM     -2    //нет прав (не залогинен, чужой объект)
#define WM_ERR_STATE    -3    //не зарегистрирован / уже зарегистрирован / слот занят
#define WM_ERR_NOMEM    -4    //не хватило памяти под сетку ячеек
#define WM_ERR_BUSY     -5    //на терминале живые процессы (TTY_CLOSE)

#define WM_TTY_AUTO      0xFFFFFFFFu   //WM_OP_TTY_OPEN: Выбрать свободный слот автоматически
#define WM_HOTKEY_MAX    8             //Размер таблицы глобальных хоткеев WM
#define WM_CELL_TRANSPARENT 0xFFFFFFFFu //bg ячейки "без заливки"

//Ячейка сетки терминала (ABI-копия console_cell_t из include-kernel/kconsole.h)
typedef struct
{
    uint32_t codepoint;      //Unicode codepoint, ' ' или 0 = пусто
    uint32_t color;
    uint32_t bg;             //WM_CELL_TRANSPARENT = прозрачно, иначе заливка
} wm_cell_t;

typedef struct
{
    uint32_t tty_id;
    //WM_OP_TTY_OPEN: Размер консоли окна в знакоместах (0 = вся сетка).
    //Остальные операции поля не читают
    uint32_t cols;
    uint32_t rows;
} wm_tty_arg_t;

typedef struct
{
    uint32_t count;                        //0 = очистить таблицу
    uint32_t events[WM_HOTKEY_MAX];        //packed-события scancode | type<<8 (только нажатия)
} wm_hotkey_arg_t;

typedef struct
{
    uint32_t tty_id;
    uint32_t row, col, rows, cols;         //регион сетки
    uint32_t x, y;                         //пиксельные координаты на экране
    uint32_t fill_color;                   //заливка ячеек с прозрачным bg
} wm_blit_arg_t;

typedef struct
{
    //in:
    uint32_t tty_id;
    uint32_t reset_bbox;                   //1 = после чтения сбросить прямоугольник перерисовки
    //out:
    uint32_t state;                        //1 = слот открыт
    uint32_t cols, rows;                   //знакомест
    uint32_t cell_w, cell_h;               //пикселей на ячейку
    uint32_t cursor_col, cursor_row;       //позиция текстового курсора (ячейки)
    uint32_t cursor_code;                  //глиф курсора (кодпойнт)
    uint32_t cursor_period;                //период мигания в тиках
    uint32_t tick_count;                   //текущий тик системы (фаза мигания = tick/period)
    uint32_t dirty_generation;             //поколение изменений (растет при каждой правке сетки)
    uint32_t bbox_row, bbox_col;           //прямоугольник перерисовки (0 строк, если пусто)
    uint32_t bbox_rows, bbox_cols;
    uint32_t fgcolor, bgcolor;             //текущие SGR-цвета терминала
    uint32_t kernel_line_active;           //идет cooked-набор строки (курсор ядра)
    uint32_t line_edit_active;             //курсор ведет редактор Ring 3 (Сехмет)
} wm_tty_info_t;

typedef struct
{
    uint32_t tty_id;
    uint32_t row, col, rows, cols;         //откуда копировать
    wm_cell_t *cells;                      //Ring 3 буфер (не менее rows*cols ячеек)
    uint32_t max_cells;
} wm_cells_arg_t;

typedef struct
{
    uint32_t tty_id;                       //терминал окна (должен быть открыт)
    const char *path;                      //программа (Ring 3 указатель)
    const char *cmdline;                   //argv или NULL (без перенаправлений >/<)
} wm_spawn_arg_t;



#endif
