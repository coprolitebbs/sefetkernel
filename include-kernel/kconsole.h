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

#ifndef KCONSOLE_H
#define KCONSOLE_H

#include <stdint.h>
#include <stddef.h>
#include "config.h"

//Границы виртуального текстового окна вывода

#define CONSOLE_COLS     128  //1024 / 8
#define CONSOLE_ROWS     96   //768 / 8
#define LINE_HEIGHT      8    //Высота шрифта 8 пикселей

#define LINE_BUFFER_SIZE 1024

//Максимальное количество слотов tty в системе.
//Заголовки tty_t - статический массив, сетка ячеек каждого слота выделяется лениво (kernel heap)
//при первом использовании
//Слот 0 - системная консоль (kprintf, login, дискетный режим).
//Слоты 1..N-1 - терминалы окон для оконного менеджера Ring 3.
#define TTY_TERMINALS_COUNT 6
#define MAX_CURSOR_TICK_COUNT 40
#define DEFAULT_CURSOR_CODEPOINT  0x2588   //U+2588 FULL BLOCK

//Размер пер-tty очереди событий клавиатуры
//(упакованные события scancode | type<<8, формат ринга драйвера клавиатуры)
#define TTY_KBD_BUF_SIZE 128

#define CLIPBOARD_MAX_BYTES (1024u * 1024u)    //1 MB cap

#define ANSI_BUF_SIZE 32

//Дефолтные системные цвета для сброса (\x1B[0m)
#define DEFAULT_FG_COLOR 0x00FFFFFF //Белый
#define DEFAULT_BG_COLOR 0x00000000 //Черный

extern uint32_t text_cursor_x;
extern uint32_t text_cursor_y;

extern uint32_t console_bgcolor;
extern uint32_t console_fgcolor;

//Состояния конечного автомата ANSI парсера
typedef enum
{
    ANSI_STATE_NORMAL = 0,
    ANSI_STATE_ESC,      //Поймали символ Escape (0x1B)
    ANSI_STATE_CSI       //Поймали управляющий символ '['
} ansi_state_t;



typedef struct
{
    uint32_t codepoint;   //Unicode codepoint, 0 = пусто
    uint32_t color;
    uint32_t bg;        //0xFFFFFFFF = прозрачно, иначе - заливка
} console_cell_t;




typedef struct
{
    uint8_t  *data;
    uint32_t  size;
    uint32_t  cap;
} tty_clipboard_t;

//Структура параметров и состояния виртуального терминала TTY
typedef struct tty
{
    int id;                                     //Идентификатор терминала (0, 1, 2...)
    char line_buffer[LINE_BUFFER_SIZE];         //Локальный буфер ввода строки ядра
    volatile uint32_t copied_bytes;            //Сколько байт накоплено в line_buffer
    volatile bool line_ready;                   //Флаг готовности строки (нажат Enter)

    volatile uint32_t line_cursor_pos;          //Индекс курсора внутри line_buffer (0 .. copied_bytes)
    volatile bool cursor_visible;               //Флаг фазы мигания: true = инверсный блок, false = обычный символ
    uint32_t last_blink_tick;                   //На каком тике таймера последний раз меняли фазу мигания
    uint32_t cursor_tick_count;                 //Максимальное количество тиков таймера для задержки мигания курсора
    //char cursor_code;                          //Дефолтный код курсорного блока в кодовой таблице
    uint32_t cursor_code;                       //Дефолтный код курсорного блока в кодовой таблице

    //Координаты начала ввода (отступ Shell)
    uint32_t input_start_x;
    uint32_t input_start_y;

    //Редактор строки Ring-3 (Сехмет и другие raw-шеллы).
    //(kconsole_update_cursor)
    volatile bool line_edit_active;             //Курсор строки управляется из Ring-3
    uint32_t line_anchor_x;                     //Привязка: колонка начала строки (в ячейках)
    uint32_t line_anchor_y;                     //Привязка: экранная строка начала строки ввода
    volatile uint32_t line_cursor_off;          //Смещение курсора от якоря, в ячейках
    volatile bool line_cursor_drawn;            //Глиф курсора сейчас нарисован на экране
    uint32_t line_cursor_cell_x;                //Ячейка, где глиф нарисован (для восстановления)
    uint32_t line_cursor_cell_y;

    //Канонический редактор строки ядра (cooked STDIN, systemcall_file_read).
    //Строку до Enter набирает ядро:
    //Эхо, Backspace/DEL, стрелки, HOME/END,
    //Ctrl+C и мигающий курсор в ячейке kernel_cursor_row/col.
    //Позиция курсора считается от конца строки (kernel_end_row/col)
    volatile bool kernel_line_active;           //Идет набор строки (cooked)
    int32_t kernel_cursor_row;                  //Ячейка курсора набора (для мигания)
    int32_t kernel_cursor_col;
    int32_t kernel_end_row;                     //Первая свободная ячейка за последним символом строки
    int32_t kernel_end_col;
    volatile uint32_t line_sent_bytes;          //Сколько байт готовой строки уже отдано приложению
    bool kernel_ctrl_down;                      //Зажат ли Ctrl (для Ctrl+C)
    bool kernel_e0_prefix;                      //Пришел ли префикс 0xE0 расширенных клавиш

    //Индивидуальные экранные координаты курсора для данного TTY
    uint32_t cursor_x;
    uint32_t cursor_y;

    //Deferred wrap (семантика VT100/xterm):
    //Печать в последней колонке не переносит курсор немедленно -
    //перенос откладывается до печати следующего символа
    bool pending_wrap;

    //Ширина/высота консоли в знакоместах
    uint32_t console_cols;
    uint32_t console_rows;

    //Размер одной ячейки (берётся из шрифта активной локали)
    uint32_t cell_w;
    uint32_t cell_h;

    //Раскладка консоли
    uint8_t active_layout;

    //PID процесса, владеющего вводом на этом терминале (foreground процесс)
    uint32_t foreground_pid;

    uint32_t cooked_reader_pid;

    //Сессия терминала (Unix DAC):
    //Креды юзера, выполнившего вход через login.
    //UID_NOBODY (0xFFFF, см. task.h) = вход еще не выполнен.
    //Заполняется SYS_LOGIN, по непустой сессии kernel_init_thread продолжает загрузку
    uint32_t session_uid;
    uint32_t session_gid;
    uint32_t session_su;

    //=== Оконный фундамент ===

    //Пер-tty очередь событий клавиатуры.
    //Заполняется перекачкой из единого кольца драйвера клавиатуры (kconsole_kbd_pump) в tty,
    //находящийся в фокусе ввода (kbd_focus_tty).
    //Читатели (cooked/raw SYS_READ, SYS_KBD_HIT) потребляют только свой tty
    uint32_t kbd_buf[TTY_KBD_BUF_SIZE];
    volatile uint32_t kbd_head;
    volatile uint32_t kbd_tail;
    //Событий нажатия (type = 1) в очереди.
    //Отпускания после последнего нажатия остаются стоять в kbd_buf - head != tail
    //не значит "есть что читать".
    //Считается в перекачке/чтении, зеркалится в разделяемую страницу клавиатуры WM (WM_OP_KBD_MAP)
    volatile uint32_t kbd_press_count;

    //Пер-tty состояние тракта вывода
    uint32_t fgcolor;                  //Текущий цвет текста (SGR 30..37/38;2)
    uint32_t bgcolor;                  //Текущий цвет фона (SGR 40..47/48;2)
    bool     bg_active;                //true - ячейки заливаются bgcolor
    ansi_state_t ansi_state;           //Состояние ANSI-автомата
    char     ansi_buf[ANSI_BUF_SIZE];  //Накопитель параметров CSI
    uint32_t ansi_buf_idx;
    uint32_t utf8_acc;                 //Незавершенная UTF-8 последовательность
    uint32_t utf8_min;
    int      utf8_need;

    //Сетка ячеек.
    //Выделяется лениво в kernel heap при первом использовании слота (tty_ensure_matrix),
    //освобождается при закрытии терминала.
    //Типизированный указатель сохраняет синтаксис matrix[r][c]
    console_cell_t (*matrix)[CONSOLE_COLS];
    bool matrix_alloc;

    //=== Оконный менеджер (SYS_WM_IOCTL) ===

    //Слот открыт как терминал окна (WM_OP_TTY_OPEN).
    //Слот 0 - системная консоль, у него флага не бывает
    volatile bool wm_open;

    //Прямоугольник перерисовки для делегированного режима
    volatile uint32_t dirty_generation;
    volatile bool     dirty_any;
    volatile uint32_t dirty_row0, dirty_col0;      //верхний левый угол (включительно)
    volatile uint32_t dirty_row1, dirty_col1;      //нижний правый угол (включительно)
} tty_t;


// Глобальные переменные подсистемы TTY
extern tty_t tty_terminals[TTY_TERMINALS_COUNT];
extern tty_t *current_tty;

//Индекс tty (в tty_terminals), в который перекачиваются события клавиатуры.
//Меняет только оконный менеджер (этап SYS_WM_IOCTL), пока всегда 0
extern uint32_t kbd_focus_tty;

//Делегированный режим:
//Экран рисует оконный менеджер Ring 3.
//В этом режиме ядро ведет только сетки ячеек и состояние терминалов:
//Все обращения к fb-> (глифы, заливки, скролл, курсор) маршрутизируются.
//Пока никто не зарегистрировался, флаг false и поведение как раньше
void kconsole_set_delegated(bool on);
bool kconsole_is_delegated(void);

//Перекачка событий клавиатуры:
//Кольцо драйвера -> очередь tty фокуса.
//Вызывается перед любым чтением ввода, перекачивать может любая задача,
//события всегда попадают в tty фокуса, а не в tty читателя
void kconsole_kbd_pump(void);
//Взять событие из очереди указанного tty (false - очередь пуста)
bool kconsole_kbd_pop(tty_t *t, uint32_t *packed);
//Есть ли в очереди tty событие нажатия (type=1, как старый KBHIT)
bool kconsole_kbd_has_press(tty_t *t);

//Выделить сетку ячеек слоту tty, если еще не выделена (ленивое выделение).
//false - не хватило памяти
bool tty_ensure_matrix(tty_t *t);

//=== Работа с сеткой ячеек (для композинга оконным менеджером) ===
//Расширить прямоугольник перерисовки одной ячейкой и увеличить версию.
//Вызывается из всех точек записи сетки
void tty_mark_dirty(tty_t *t, uint32_t row, uint32_t col);
//Вся сетка (clear/scroll/открытие слота): Версия растет один раз
void tty_mark_dirty_all(tty_t *t);

//=== Слоты окон (SYS_WM_IOCTL, реализация в wm_user.c) ===
//Открыть слот с консолью заданного размера в знакоместах (слот 0 - системная консоль, не открывается):
//cols/rows 0 или больше сетки клампятся к CONSOLE_*. Геометрия видна приложению окна
//через SYS_GET_CONSOLE_GEOMETRY, весь вывод/скролл ядра идут в этих границах.
//Сетка матрицы выделяется целиком (CONSOLE_*), консоль - заданное окно внутри нее
bool tty_wm_open_slot_sized(uint32_t id, uint32_t cols, uint32_t rows);
//Закрыть слот:
//Сетка освобождается, редакторы гаснут, фокус уходит в 0.
//Вызову предшествует убийство процессов терминала (WM_ERR_BUSY защищает от чужих)
void tty_wm_close_slot(uint32_t id);

//Растеризация региона сетки в пиксели экрана (WM_OP_TTY_BLIT).
//Шрифт терминала, прозрачные ячейки возвращают обои (clear_tile), без обоев - fill_color.
//Вызывается только из SYS_WM_IOCTL (WM - хозяин экрана в делегированном режиме)
void kconsole_blit_cells_to_fb(tty_t *t, uint32_t row, uint32_t col,
                               uint32_t rows, uint32_t cols,
                               uint32_t px, uint32_t py, uint32_t fill_color);

//Вывод в конкретный терминал (Ring-3 приложения пишут в свой tty, ядро -
//в current_tty через варианты без суффикса)
void kernel_stdout_write_char_to(tty_t *t, char c, uint32_t color);
void kernel_stdout_write_codepoint_to(tty_t *t, uint32_t cp, uint32_t color);
void kconsole_clear_screen_to(tty_t *t);
void kconsole_scroll_up_to(tty_t *t);
void kconsole_line_cursor_show_to(tty_t *t);
void kconsole_line_cursor_hide_to(tty_t *t);
void kconsole_line_cursor_draw_at_to(tty_t *t, uint32_t cell_x, uint32_t cell_y, bool draw_glyph);
void kconsole_line_cursor_cell_to(tty_t *t, uint32_t *cell_x, uint32_t *cell_y);

//Состояние сессии терминала:
//true, если на терминале id выполнен вход (SYS_LOGIN проставил session_uid != UID_NOBODY).
//Иначе false, out_* не трогаются.
//Используется kernel_init_thread как гейт загрузки
bool kconsole_tty_logged_in(uint32_t id, uint32_t *out_uid, uint32_t *out_gid, uint32_t *out_su);

void kconsole_get_render_coords(uint32_t buffer_idx, uint32_t *out_x, uint32_t *out_y);
void kconsole_update_cursor(void);
//Мгновенно нарисовать/стереть мигающий курсор строки Ring-3 (SYS_TTY_LINE_EDIT).
//show рисует глиф в текущей позиции, hide восстанавливает ячейку из сетки
void kconsole_line_cursor_show(void);
void kconsole_line_cursor_hide(void);
//Нарисовать/стереть глиф курсора в конкретной ячейке (cooked-редактор ядра:
//позиция приходит уже пересчитанной от конца строки)
void kconsole_line_cursor_draw_at(uint32_t cell_x, uint32_t cell_y, bool draw_glyph);
//Ячейка курсора строки Ring-3 по якорю и смещению (SYS_TTY_LINE_EDIT)
void kconsole_line_cursor_cell(uint32_t *cell_x, uint32_t *cell_y);
void kernel_stdout_write_codepoint(uint32_t cp, uint32_t color);
void kernel_stdout_write_char(char c, uint32_t color);
void kconsole_clear_current_line(void);

//Интерфейсы сетки ячеек ядра
void kconsole_scroll_up(void);
void kconsole_redraw_screen(void);
uint32_t kconsole_get_char_at(uint32_t col, uint32_t row);

void kconsole_clear_screen(void);

void kprintf(const char *format, ...);

void kconsole_init(void);
void kconsole_reconfigure(cfg_file_t *cfg);

//Пересчет геометрии консолей под текущий режим графического слоя и очистка экрана.
//Вызывается после успешной смены видеорежима на ходу (SYS_GRAPH_INFO, op GRAPH_INFO_SET_MODE)
void kconsole_mode_changed(void);

void kconsole_reset_utf8_state(tty_t *t);

void kernel_clipboard_set(const uint8_t *src, uint32_t size);
uint32_t kernel_clipboard_get(uint8_t *dst, uint32_t max_size);
void kernel_clipboard_clear(void);

#endif
