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
                                 //Выход: Геометрия, курсор, итерация и прямоугольник перерисовки)
#define WM_OP_TTY_GET_CELLS 9    //Копия ячеек сетки наружу: uarg = wm_cells_arg_t (для собственной
                                 //растеризации WM;
                                 //ячейка = wm_cell_t, раскладка как console_cell_t)
#define WM_OP_TTY_SPAWN     10   //Запуск процесса в терминале окна: uarg = wm_spawn_arg_t.
                                 //Дочерняя задача получает tty_id окна (обычный spawn наследует tty
                                 //спавнера - WM сидит в tty 0). -> eax = pid или WM_ERR_*
#define WM_OP_QUERY         11   //Состояние подсистемы, доступно всем процессам (и до регистрации):
                                 //eax = 1 - WM зарегистрирован, экран в делегированном режиме
                                 //(прямые fb-сисколлы чужим процессам запрещены), 0 - экран свободен

//=== GUI-слоты: Канал канвасов "клиент -> WM" ===
//Клиент (любая залогиненная задача) рисует окно в собственный канвас и выкладывает
//его в ядерный буфер GUI-слота (WM_OP_WIN_PUT).
//Ядро помечает слот измененным (генерация + bbox).
//WM находит слоты через WM_OP_WIN_QUERY, забирает пиксели
//(WM_OP_WIN_GET) и композирует как обычные окна (декор рисует WM, клиент - лицо).
//События (мышь в координатах контента, фокус) WM кладет в кольцо слота
//(WM_OP_WIN_PUSH_EVENTS), клиент читает (WM_OP_WIN_GET_EVENTS).
#define WM_OP_WIN_OPEN       12  //Открыть GUI-слот: uarg = wm_win_open_arg_t.
                                 //Доступно любой залогиненной задаче (не только WM),
                                 //требует зарегистрированного WM (иначе WM_ERR_STATE).
                                 //Ядро выделяет буфер w*h*cpp (native формат экрана).
                                 //-> eax = win_id (1..WM_GUI_MAX) или WM_ERR_*
#define WM_OP_WIN_CLOSE      13  //Закрыть GUI-слот: uarg = wm_win_pix_arg_t (нужен только win_id).
                                 //Владелец или WM. Буфер освобождается (при смерти владельца
                                 //слоты закрываются сами)
#define WM_OP_WIN_PUT        14  //Выложить регион канваса в слот: uarg = wm_win_pix_arg_t.
                                 //Только владелец. Копия построчно из Ring 3 буфера клиента,
                                 //поколение++, bbox объединяется
#define WM_OP_WIN_GET        15  //Копия региона слота наружу: uarg = wm_win_pix_arg_t.
                                 //Только WM (композинг)
#define WM_OP_WIN_QUERY      16  //Состояние GUI-слота: uarg = wm_win_info_arg_t.
                                 //Доступно всем залогиненным задачам; reset_bbox - только WM
#define WM_OP_WIN_PUSH_EVENTS 17 //События окна в кольцо слота: uarg = wm_win_ev_arg_t.
                                 //Только WM; при переполнении кольца лишние отбрасываются
#define WM_OP_WIN_GET_EVENTS 18  //Чтение событий окна из кольца: uarg = wm_win_ev_arg_t.
                                 //Только владелец. -> eax = сколько событий прочитано
#define WM_OP_WIN_RESIZE     19  //Изменить размер контента GUI-слота: uarg = wm_win_resize_arg_t.
                                 //Только WM (live-ресайз курсором). Ядро перевыделяет буфер,
                                 //копирует пересечение (верх-лево), поколение++, bbox = весь контент;
                                 //клиент узнает новый размер через WIN_QUERY
#define WM_OP_TTY_RESIZE     20  //Изменить размер консоли терминала окна: uarg = wm_tty_arg_t
                                 //(tty_id, cols, rows). Только WM. Матрица всегда
                                 //CONSOLE_COLS x CONSOLE_ROWS - меняется только видимый размер:
                                 //курсор/cooked-состояние клампятся, вся сетка помечается как dirty.
                                 //Приложения видят новую геометрию через SYS_GET_CONSOLE_GEOMETRY
#define WM_OP_WIN_SCAN       21  //Сводка всех GUI-слотов одним вызовом: uarg = wm_win_scan_arg_t.
                                 //Только WM.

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

//=== GUI-слоты: Константы ===
#define WM_GUI_MAX       8             //Максимум GUI-окон в системе
//Лимит пикселей контента одного окна: полный экран 1024x768 - развернутое
//GUI-окно получает контент размером со весь экран (буфер слота в kernel heap
//до 786432*cpp = 3МБ при 32bpp, клиентский канвас столько же в Ring 3)
#define WM_GUI_MAX_PIX   (1024u * 768u)
#define WM_GUI_EV_RING   64            //Емкость кольца событий окна

//Упаковка события окна (32 бита): type в битах 30..31.
//MOUSE: биты 0..9 - x контента + 512 (диапазон -512..511), биты 10..19 - y + 512,
//       биты 20..22 - кнопки (бит0 left, бит1 right, бит2 middle)
//FOCUS: биты 0..0 - 1 = окно получило фокус, 0 = потеряло
#define WM_GUI_EV_TYPE_MOUSE   0x00000000u
#define WM_GUI_EV_TYPE_FOCUS   0x40000000u
#define WM_GUI_EV_TYPE_MASK    0xC0000000u
#define WM_GUI_EV_X_OFF        512
#define WM_GUI_EV_COORD_MASK   0x3FFu
#define WM_GUI_EV_BTN_SHIFT    20
#define WM_GUI_EV_BTN_MASK     0x7u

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

//=== GUI-слоты: Структуры аргументов ===

typedef struct
{
    //in:
    uint32_t w, h;                         //размер контента в пикселях (1..WM_GUI_MAX_PIX)
    const char *title;                     //заголовок титлбара (NULL = имя процесса)
    //out:
    uint32_t win_id;                       //1..WM_GUI_MAX, 0 = отказ
    uint32_t cpp;                          //байт на пиксель буфера (native формат экрана)
} wm_win_open_arg_t;

//PUT/GET пикселей и WIN_CLOSE (нужен только win_id)
typedef struct
{
    uint32_t win_id;
    uint32_t x, y, w, h;                   //регион контента (WIN_CLOSE не читает)
    uint32_t pitch;                        //pitch буфера Ring 3 в байтах (строки региона)
    void *pix;                             //PUT: источник, GET: приемник
} wm_win_pix_arg_t;

typedef struct
{
    uint32_t win_id;
    uint32_t w, h;                         //новый размер контента в пикселях
} wm_win_resize_arg_t;

typedef struct
{
    //in:
    uint32_t win_id;
    uint32_t reset_bbox;                   //1 = после чтения сбросить bbox (использует WM)
    //out:
    uint32_t state;                        //1 = слот открыт, 0 = нет такого/закрыт
    uint32_t w, h;                         //размер контента
    uint32_t cpp;
    uint32_t owner_pid;
    uint32_t owner_tty;                    //tty клиента (для фокуса клавиатуры)
    char     title[32];
    uint32_t dirty_generation;
    uint32_t bbox_x, bbox_y, bbox_w, bbox_h;
} wm_win_info_arg_t;

typedef struct
{
    uint32_t win_id;
    uint32_t count;                        //PUSH: сколько событий в events
    uint32_t max;                          //GET: емкость буфера (PUSH не читает)
    uint32_t *events;                      //PUSH: источник, GET: приемник
} wm_win_ev_arg_t;

//WM_OP_WIN_SCAN: Сводка GUI-слотов одним вызовом (только WM).
//Записи идут по слотам 1..WM_GUI_MAX (win[i] - слот win_id = i + 1),
//отсутствующие слоты отдаются записью с state = 0
// - это "слота нет", окно закрывается
typedef struct
{
    uint32_t state;                        //1 = слот открыт, 0 = слота нет
    uint32_t w, h, cpp;                    //размер контента, байт на пиксель
    uint32_t owner_pid;
    uint32_t owner_tty;                    //tty клиента (для фокуса клавиатуры)
    uint32_t dirty_generation;
    uint32_t bbox_x, bbox_y, bbox_w, bbox_h;
} wm_win_scan_rec_t;

typedef struct
{
    //in:
    uint32_t reset_bbox;                   //1 = поглотить bbox всех открытых слотов после копирования
    //out:
    uint32_t count;                        //сколько записей заполнено (всегда WM_GUI_MAX)
    wm_win_scan_rec_t win[WM_GUI_MAX];     //win[i] - слот win_id = i + 1
} wm_win_scan_arg_t;

#endif
