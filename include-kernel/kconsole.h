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

#define TTY_TERMINALS_COUNT 1
#define MAX_CURSOR_TICK_COUNT 40
#define DEFAULT_CURSOR_CODEPOINT  0x2588   //U+2588 FULL BLOCK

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

#define ANSI_BUF_SIZE 32

//Дефолтные системные цвета для сброса (\x1B[0m)
#define DEFAULT_FG_COLOR 0x00FFFFFF //Белый
#define DEFAULT_BG_COLOR 0x00000000 //Черный

typedef struct
{
    uint32_t codepoint;   //Unicode codepoint, 0 = пусто
    uint32_t color;
    uint32_t bg;        //0xFFFFFFFF = прозрачно, иначе — заливка
} console_cell_t;


#define CLIPBOARD_MAX_BYTES (1024u * 1024u)    //1 MB cap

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
    //В отличие от input_start_x/y эти поля не трогаются выводом текста:
    //их задает сам редактор через SYS_TTY_LINE_EDIT, ядро только
    //использует их для мигания курсора (kconsole_update_cursor)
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

    //Deferred wrap (семантика VT100/xterm): Печать в последней колонке не
    //переносит курсор немедленно — перенос откладывается до печати следующего
    //символа.
    bool pending_wrap;

    //Ширина/высота консоли в знакоместах
    uint32_t console_cols;
    uint32_t console_rows;

    //Размер одной ячейки (берётся из шрифта активной локали)
    uint32_t cell_w;
    uint32_t cell_h;

    //Локальная матрица экрана для возможности переключения окон (виртуальных консолей)
    console_cell_t matrix[CONSOLE_ROWS][CONSOLE_COLS];

    //Раскладка консоли
    uint8_t active_layout;

    //PID процесса, владеющего вводом на этом терминале (foreground процесс)
    uint32_t foreground_pid;

    uint32_t cooked_reader_pid;

    //Сессия терминала (Unix DAC): Креды юзера, выполнившего вход через login.
    //UID_NOBODY (0xFFFF, см. task.h) = вход еще не выполнен. Заполняется
    //SYS_LOGIN; по непустой сессии kernel_init_thread продолжает загрузку
    uint32_t session_uid;
    uint32_t session_gid;
    uint32_t session_su;
} tty_t;


// Глобальные переменные подсистемы TTY
extern tty_t tty_terminals[TTY_TERMINALS_COUNT];
extern tty_t *current_tty;

//Состояние сессии терминала:
//true, если на терминале id выполнен вход (SYS_LOGIN проставил session_uid != UID_NOBODY).
//Иначе false, out_* не трогаются.
//Используется kernel_init_thread как гейт загрузки
bool kconsole_tty_logged_in(uint32_t id, uint32_t *out_uid, uint32_t *out_gid, uint32_t *out_su);

void kconsole_get_render_coords(uint32_t buffer_idx, uint32_t *out_x, uint32_t *out_y);
void kconsole_update_cursor(void);
//Мгновенно нарисовать/стереть мигающий курсор строки Ring-3 (SYS_TTY_LINE_EDIT).
//show рисует глиф в текущей позиции, hide восстанавливает ячейку из матрицы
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

//Интерфейсы текстовой матрицы ядра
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

void kconsole_reset_utf8_state(void);

void kernel_clipboard_set(const uint8_t *src, uint32_t size);
uint32_t kernel_clipboard_get(uint8_t *dst, uint32_t max_size);
void kernel_clipboard_clear(void);

#endif
