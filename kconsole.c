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

#include "include-kernel/kconsole.h"
#include <stdint.h>
#include <stddef.h>
#include "include-kernel/draw.h"
#include "include-kernel/debug.h"
#include "include-kernel/comdebug.h"
#include "include-kernel/use_drivers.h"
#include "include-kernel/graphic_layer.h"
#include "include-kernel/syscalls.h"
#include "include-kernel/config.h"
#include "include-kernel/locale.h"
#include "include-kernel/kbd_translate.h"
#include "include-kernel/lib.h"
#include "include-kernel/kernel_heap.h"
#include "include-kernel/kload_screen.h"
#include "include-kernel/wm_user.h"

uint32_t console_bgcolor = 0x00000000;
uint32_t console_fgcolor = 0x00FFFFFF;

//Дефолтная палитра (из boot.cfg):
//Cлужит исходной для fgcolor/bgcolor каждого tty.
//После старта цвет вывода каждого терминала живет в tty_t:
//SGR-команды приложения меняют его только в своем tty

//Индекс tty, в который перекачиваются события клавиатуры (kconsole_kbd_pump).
//Меняется оконным менеджером через будущий SYS_WM_IOCTL, до того всегда 0
uint32_t kbd_focus_tty = 0;

//Делегированный режим (оконный менеджер Ring 3 рисует экран сам):
//Ядро ведет только сетки ячеек и состояние терминалов, все обращения к fb->
//(глифы, заливки, скролл, мигание курсора) гейтятся этим флагом.
//Включается вместе с будущим SYS_WM_IOCTL, без него поведение прежнее
static bool console_delegated = false;

void kconsole_set_delegated(bool on)
{
    console_delegated = on;
    //Возврат в консольный режим:
    //Ядро снова владеет экраном, восстанавливаем картинку текущего терминала
    if (!on) kconsole_redraw_screen();
}

bool kconsole_is_delegated(void)
{
    return console_delegated;
}

static const uint32_t ansi_color_table[8] =
{
    0x00000000, //0: Черный
    0x00AA0000, //1: Красный
    0x0000AA00, //2: Зеленый
    0x00AA5500, //3: Коричневый/Желтый
    0x000000AA, //4: Синий
    0x00AA00AA, //5: Пурпурный
    0x0000AAAA, //6: Циановый
    0x00AAAAAA  //7: Светло-серый
};

tty_t tty_terminals[TTY_TERMINALS_COUNT];
tty_t *current_tty = nullptr;
static tty_clipboard_t tty_clipboards[TTY_TERMINALS_COUNT];

//Буфер обмена

static tty_clipboard_t *clipboard_for_current(void)
{
    if (!current_tty) return NULL;
    int idx = current_tty->id;
    if (idx < 0 || idx >= TTY_TERMINALS_COUNT) return NULL;
    return &tty_clipboards[idx];
}


void kernel_clipboard_set(const uint8_t *src, uint32_t size)
{
    tty_clipboard_t *cb = clipboard_for_current();
    if (!cb) return;
    if (size > CLIPBOARD_MAX_BYTES) size = CLIPBOARD_MAX_BYTES;
    if (size > cb->cap)
    {
        uint32_t nc = cb->cap ? cb->cap : 256;
        while (nc < size) nc *= 2;
        if (nc > CLIPBOARD_MAX_BYTES) nc = CLIPBOARD_MAX_BYTES;
        uint8_t *nb = (uint8_t*)kmalloc(nc);
        if (!nb) return;
        if (cb->data) kfree(cb->data);
        cb->data = nb;
        cb->cap  = nc;
    }
    if (src && size) memcpy(cb->data, src, size);
    cb->size = size;
}

uint32_t kernel_clipboard_get(uint8_t *dst, uint32_t max_size)
{
    tty_clipboard_t *cb = clipboard_for_current();
    if (!cb) return 0;
    if (!dst || max_size == 0) return cb->size;
    uint32_t copy = cb->size < max_size ? cb->size : max_size;
    if (copy) memcpy(dst, cb->data, copy);
    return copy;
}

void kernel_clipboard_clear(void)
{
    tty_clipboard_t *cb = clipboard_for_current();
    if (!cb) return;
    cb->size = 0;
}

//===============================================
//Выделить слоту tty сетку ячеек в kernel heap (ленивое выделение).
//Синтаксис matrix[r][c] сохраняется за счет типа указателя
bool tty_ensure_matrix(tty_t *t)
{
    if (!t) return false;
    if (t->matrix) return true;
    void *mem = kmalloc(CONSOLE_ROWS * CONSOLE_COLS * sizeof(console_cell_t));
    if (!mem) return false;
    t->matrix = (console_cell_t (*)[CONSOLE_COLS])mem;
    t->matrix_alloc = true;
    for (uint32_t r = 0; r < CONSOLE_ROWS; r++)
    {
        for (uint32_t c = 0; c < CONSOLE_COLS; c++)
        {
            t->matrix[r][c].codepoint = ' ';
            t->matrix[r][c].color = t->fgcolor;
            t->matrix[r][c].bg = 0xFFFFFFFF;
        }
    }
    return true;
}

//=== Прямоугольник перерисовки: Область изменившихся ячеек сетки и версию для композитинга ===

//Расширить прямоугольник перерисовки одной ячейкой и увеличить версию.
//Координаты вне сетки игнорируются (пишущие точки уже клампят сами)
void tty_mark_dirty(tty_t *t, uint32_t row, uint32_t col)
{
    if (!t || row >= t->console_rows || col >= t->console_cols) return;
    if (!t->dirty_any)
    {
        t->dirty_row0 = row;
        t->dirty_col0 = col;
        t->dirty_row1 = row;
        t->dirty_col1 = col;
        t->dirty_any  = true;
    }
    else
    {
        if (row < t->dirty_row0) t->dirty_row0 = row;
        if (col < t->dirty_col0) t->dirty_col0 = col;
        if (row > t->dirty_row1) t->dirty_row1 = row;
        if (col > t->dirty_col1) t->dirty_col1 = col;
    }
    t->dirty_generation++;
    //Разделяемая сетка:
    //Версия в заголовок слота - WM видит смену сетки без syscall
    //(отметка после правки ячеек - порядок seqlock соблюден)
    wm_tty_sh_mark(t);
}

//Вся сетка изменена (clear/scroll/открытие слота):
//Версия растет один раз, чтобы всплеск изменений не накручивал счетчик лишний раз
void tty_mark_dirty_all(tty_t *t)
{
    if (!t) return;
    t->dirty_row0 = 0;
    t->dirty_col0 = 0;
    t->dirty_row1 = (t->console_rows > 0) ? t->console_rows - 1 : 0;
    t->dirty_col1 = (t->console_cols > 0) ? t->console_cols - 1 : 0;
    t->dirty_any  = true;
    t->dirty_generation++;
    //Разделяемая сетка: версия в заголовок слота
    wm_tty_sh_mark(t);
}

//=== Слоты терминалов окон ===

//Открыть слот с консолью заданного размера (WM_OP_TTY_OPEN, cols/rows из wm_tty_arg_t):
//Приложения окна видят геометрию cols x rows через SYS_GET_CONSOLE_GEOMETRY,
//вывод/скролл/редакторы ядра ограничены ею, матрица выделяется целиком (CONSOLE_*),
//чтобы resize окна в будущем не требовал перераспределения сетки
bool tty_wm_open_slot_sized(uint32_t id, uint32_t cols, uint32_t rows)
{
    if (id == 0 || id >= TTY_TERMINALS_COUNT) return false;
    tty_t *t = &tty_terminals[id];
    if (t->wm_open) return false;
    if (!tty_ensure_matrix(t)) return false;   //Не хватило kernel heap

    //Геометрия консоли окна (0/перебор -> вся сетка)
    if (cols == 0 || cols > CONSOLE_COLS) cols = CONSOLE_COLS;
    if (rows == 0 || rows > CONSOLE_ROWS) rows = CONSOLE_ROWS;
    t->console_cols = cols;
    t->console_rows = rows;

    //Стартовая палитра терминала - до чистки сетки (ячейки должны получить
    //именно ее, см. комментарий ниже)
    t->fgcolor = console_fgcolor;
    t->bgcolor = console_bgcolor;
    t->bg_active = false;

    //Чистая сетка, пробелы в стартовой палитре терминала, прозрачный фон.
    //Матрица целиком:
    //У разделяемой сеткистраницы свежие из PMM - рассчитывать на чистый хвост после
    //ensure_matrix нельзя (ресайз окна расширяет видимую область на бывший хвост)
    for (uint32_t r = 0; r < CONSOLE_ROWS; r++)
    {
        for (uint32_t c = 0; c < CONSOLE_COLS; c++)
        {
            t->matrix[r][c].codepoint = ' ';
            t->matrix[r][c].color = t->fgcolor;
            t->matrix[r][c].bg = 0xFFFFFFFF;
        }
    }
    t->cursor_x = 0;
    t->cursor_y = 0;
    t->pending_wrap = false;
    t->input_start_x = 0;
    t->input_start_y = 0;
    t->line_cursor_pos = 0;
    //Тракты вывода и редакторы строк
    kconsole_reset_utf8_state(t);
    t->line_edit_active = false;
    t->line_anchor_x = 0;
    t->line_anchor_y = 0;
    t->line_cursor_off = 0;
    t->line_cursor_drawn = false;
    t->kernel_line_active = false;
    t->kernel_cursor_row = 0;
    t->kernel_cursor_col = 0;
    t->kernel_end_row = 0;
    t->kernel_end_col = 0;
    t->copied_bytes = 0;
    t->line_ready = false;
    t->line_sent_bytes = 0;
    t->line_buffer[0] = '\0';
    t->cooked_reader_pid = 0;
    t->foreground_pid = 0;
    //Ринг клавиатуры - пустой
    t->kbd_head = 0;
    t->kbd_tail = 0;
    t->kbd_press_count = 0;

    t->wm_open = true;
    tty_mark_dirty_all(t);
    return true;
}

//Закрыть слот окна (WM_OP_TTY_CLOSE / развалка после смерти WM):
//Сетка освобождается, редакторы гаснут, фокус уходит в системную консоль.
//Живые процессы на терминале должен убить вызывающий до закрытия
void tty_wm_close_slot(uint32_t id)
{
    if (id == 0 || id >= TTY_TERMINALS_COUNT) return;
    tty_t *t = &tty_terminals[id];
    if (!t->wm_open && !t->matrix) return;

    t->wm_open = false;
    t->line_edit_active = false;
    t->line_cursor_drawn = false;
    t->kernel_line_active = false;
    t->cooked_reader_pid = 0;
    t->kbd_head = 0;
    t->kbd_tail = 0;
    t->kbd_press_count = 0;
    if (t->matrix)
    {
        if (t->matrix_alloc)
        {
            kfree(t->matrix);
            t->matrix_alloc = false;
        }
        else
        {
            //Разделяемая сетка: Физический блок заголовок+матрица
            wm_tty_sh_release(id);
        }
        t->matrix = nullptr;
        t->matrix_alloc = false;
    }
    if (kbd_focus_tty == id) kbd_focus_tty = 0;
}

//Растеризация региона сетки ячеек в пиксели экрана (WM_OP_TTY_BLIT)
void kconsole_blit_cells_to_fb(tty_t *t, uint32_t row, uint32_t col,
                               uint32_t rows, uint32_t cols,
                               uint32_t px, uint32_t py, uint32_t fill_color)
{
    if (!t || !t->matrix || !fb || !fb->fill_rect || !fb->draw_codepoint) return;
    if (row >= t->console_rows || col >= t->console_cols) return;
    if (rows > t->console_rows - row) rows = t->console_rows - row;
    if (cols > t->console_cols - col) cols = t->console_cols - col;

    for (uint32_t r = 0; r < rows; r++)
    {
        uint32_t y = py + r * t->cell_h;
        for (uint32_t c = 0; c < cols; c++)
        {
            uint32_t x = px + c * t->cell_w;
            uint32_t ch = t->matrix[row + r][col + c].codepoint;
            uint32_t bg = t->matrix[row + r][col + c].bg;
            if (bg == 0xFFFFFFFF)
            {
                //Прозрачная ячейка: Вернуть обои (тайл 8x8) или, когда обоев нет,
                //залить цветом заливки окна
                if (fb->clear_tile)
                {
                    fb->clear_tile(x, y, fill_color);
                }
                else
                {
                    fb->fill_rect(x, y, t->cell_w, t->cell_h, fill_color);
                }
            }
            else
            {
                fb->fill_rect(x, y, t->cell_w, t->cell_h, bg);
            }
            if (ch != ' ' && ch != 0)
            {
                fb->draw_codepoint(x, y, ch, t->matrix[row + r][col + c].color);
            }
        }
    }
}

//=== Клавиатура: Перекачка в tty фокуса и пер-tty очереди ===

//Перекачка событий из единого кольца драйвера клавиатуры в очередь tty,
//находящегося в фокусе ввода.
//Вызывается перед любым чтением ввода
//Пока фокус один (0), поведение эквивалентно прежнему единому рингу.
//Выкачиваем до последнего события нажатия:
//Отпускания, оставшиеся в ринге после последнего нажатия, уйдут вместе с следующим нажатием
//с сохранением порядка - для потребителей это незаметно
void kconsole_kbd_pump(void)
{
    if (!kbd_driver_api || !kbd_driver_api->has_chars || !kbd_driver_api->get_char_blocked) return;
    if (kbd_focus_tty >= TTY_TERMINALS_COUNT) return;
    tty_t *ft = &tty_terminals[kbd_focus_tty];

    int guard = 32;   //Лимит на один вызов - не крутимся в IRQ-контексте бесконечно
    while (guard-- > 0 && kbd_driver_api->has_chars())
    {
        uint32_t packed = kbd_driver_api->get_char_blocked();
        //Глобальные хоткеи оконного менеджера: Cобытие уходит в кольцо tty самого WM,
        //а не в tty фокуса (смысл комбинаций ядро не знает, только сравнивает)
        if (wm_user_hotkey_route(packed)) continue;
        uint32_t efl;
        //cli-окно против вытеснения между записью и инкрементом головы:
        //Перекачку могут вести параллельно несколько задач
        __asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(efl) : : "memory");
        uint32_t next = (ft->kbd_head + 1) % TTY_KBD_BUF_SIZE;
        if (next != ft->kbd_tail)
        {
            ft->kbd_buf[ft->kbd_head] = packed;
            ft->kbd_head = next;
            if ((packed >> 8) == 1) ft->kbd_press_count++;
        }
        __asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(efl) : "memory");
        //Зеркало очереди клавиатуры WM (WM_OP_KBD_MAP): Ядро пишет, WM читает
        wm_kbd_sh_notify(ft);
        if (next == ft->kbd_tail) return;   //Очередь tty переполнена - как и раньше, теряем
    }
}

//Взять одно событие из очереди указанного tty (false - пуста)
bool kconsole_kbd_pop(tty_t *t, uint32_t *packed)
{
    if (!t || !packed) return false;
    kconsole_kbd_pump();
    bool ok = false;
    uint32_t efl;
    __asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(efl) : : "memory");
    if (t->kbd_tail != t->kbd_head)
    {
        *packed = t->kbd_buf[t->kbd_tail];
        t->kbd_tail = (t->kbd_tail + 1) % TTY_KBD_BUF_SIZE;
        if ((*packed >> 8) == 1) t->kbd_press_count--;
        ok = true;
    }
    __asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(efl) : "memory");
    if (ok) wm_kbd_sh_notify(t);
    return ok;
}

//Есть ли в очереди событие нажатия (type=1) - семантика прежнего KBHIT
bool kconsole_kbd_has_press(tty_t *t)
{
    if (!t) return false;
    kconsole_kbd_pump();
    uint32_t i = t->kbd_tail;
    while (i != t->kbd_head)
    {
        if ((t->kbd_buf[i] >> 8) == 1) return true;
        i = (i + 1) % TTY_KBD_BUF_SIZE;
    }
    return false;
}

//Сбрасывает незавершённую UTF-8 последовательность
//Вызывать при переключении TTY/задач и на старте строки
void kconsole_reset_utf8_state(tty_t *t)
{
    if (!t) return;
    t->utf8_acc  = 0;
    t->utf8_min  = 0;
    t->utf8_need = 0;
    t->ansi_state = ANSI_STATE_NORMAL;
    t->ansi_buf_idx = 0;
}

//Прогоняет один байт через UTF-8 декодер указанного tty
static uint32_t utf8_feed_byte(tty_t *t, uint8_t b)
{
    if (t->utf8_need == 0)
    {
        if (b < 0x80) return b;
        else if ((b & 0xE0) == 0xC0)
        {
            t->utf8_acc = b & 0x1F;
            t->utf8_need = 1;
            t->utf8_min = 0x80;
            return 0;
        }
        else if ((b & 0xF0) == 0xE0)
        {
            t->utf8_acc = b & 0x0F;
            t->utf8_need = 2;
            t->utf8_min = 0x800;
            return 0;
        }
        else if ((b & 0xF8) == 0xF0)
        {
            t->utf8_acc = b & 0x07;
            t->utf8_need = 3;
            t->utf8_min = 0x10000;
            return 0;
        }
        else return 0xFFFD;  //битый lead-байт
    }
    if ((b & 0xC0) != 0x80)
    {
        t->utf8_need = 0;    //не continuation
        return 0xFFFD;
    }
    t->utf8_acc = (t->utf8_acc << 6) | (b & 0x3F);
    t->utf8_need--;
    if (t->utf8_need > 0) return 0;
    //Проверки переполнения/суррогатов
    if (t->utf8_acc < t->utf8_min)                    return 0xFFFD;
    if (t->utf8_acc >= 0xD800 && t->utf8_acc <= 0xDFFF) return 0xFFFD;
    if (t->utf8_acc > 0x10FFFF)                       return 0xFFFD;
    return t->utf8_acc;
}




static void parse_and_execute_ansi(tty_t *t, char cmd)
{
    t->ansi_buf[t->ansi_buf_idx] = '\0';
    //Переменные для парсинга числовых аргументов
    //(до 10 параметров: truecolor SGR 38;2;R;G;B / 48;2;R;G;B требует 5)
    int args[10] = {0};
    int arg_count = 0;
    char *p = t->ansi_buf;
    while (*p && arg_count < 10)
    {
        if (*p >= '0' && *p <= '9')
        {
            args[arg_count] = 0;
            while (*p >= '0' && *p <= '9')
            {
                args[arg_count] = args[arg_count] * 10 + (*p - '0');
                p++;
            }
            arg_count++;
        }
        else
        {
            p++;
        }
    }
    switch (cmd)
    {
    case 'm':
    {
        if (arg_count == 0 || args[0] == 0)
        {
            t->fgcolor = DEFAULT_FG_COLOR;
            t->bgcolor = DEFAULT_BG_COLOR;
            t->bg_active = false;                            //сброс
            if (!console_delegated && fb && fb->set_fg) fb->set_fg(DEFAULT_FG_COLOR);
            if (!console_delegated && fb && fb->set_bg) fb->set_bg(DEFAULT_BG_COLOR);
        }
        else
        {
            for (int i = 0; i < arg_count; i++)
            {
                int code = args[i];
                if (code >= 30 && code <= 37)
                {
                    t->fgcolor = ansi_color_table[code - 30];
                    if (!console_delegated && fb && fb->set_fg) fb->set_fg(t->fgcolor);
                }
                else if (code >= 40 && code <= 47)
                {
                    t->bgcolor = ansi_color_table[code - 40];
                    t->bg_active = true;                 //взвод
                    if (!console_delegated && fb && fb->set_bg) fb->set_bg(t->bgcolor);
                }
                else if (code == 38 && i + 4 < arg_count && args[i + 1] == 2)
                {
                    //SGR 38;2;R;G;B - прямой цвет текста (0x00RRGGBB)
                    uint32_t r = (args[i + 2] > 255) ? 255 : (uint32_t)args[i + 2];
                    uint32_t g = (args[i + 3] > 255) ? 255 : (uint32_t)args[i + 3];
                    uint32_t b = (args[i + 4] > 255) ? 255 : (uint32_t)args[i + 4];
                    t->fgcolor = 0x00000000u | (r << 16) | (g << 8) | b;
                    if (!console_delegated && fb && fb->set_fg) fb->set_fg(t->fgcolor);
                    i += 4;
                }
                else if (code == 48 && i + 4 < arg_count && args[i + 1] == 2)
                {
                    //SGR 48;2;R;G;B - прямой цвет фона (0x00RRGGBB)
                    uint32_t r = (args[i + 2] > 255) ? 255 : (uint32_t)args[i + 2];
                    uint32_t g = (args[i + 3] > 255) ? 255 : (uint32_t)args[i + 3];
                    uint32_t b = (args[i + 4] > 255) ? 255 : (uint32_t)args[i + 4];
                    t->bgcolor = 0x00000000u | (r << 16) | (g << 8) | b;
                    t->bg_active = true;                 //взвод
                    if (!console_delegated && fb && fb->set_bg) fb->set_bg(t->bgcolor);
                    i += 4;
                }
                else if (code == 39) //цвет текста по умолчанию
                {
                    t->fgcolor = DEFAULT_FG_COLOR;
                    if (!console_delegated && fb && fb->set_fg) fb->set_fg(DEFAULT_FG_COLOR);
                }
                else if (code == 49) //цвет фона по умолчанию
                {
                    t->bgcolor = DEFAULT_BG_COLOR;
                    t->bg_active = false;
                    if (!console_delegated && fb && fb->set_bg) fb->set_bg(DEFAULT_BG_COLOR);
                }
            }
        }
        break;
    }
    case 'H': //Спецификатор CUP (Позиционирование курсора)
    case 'f':
    {
        if (arg_count >= 2)
        {
            //Терминальные координаты ANSI начинаются с 1,1
            int row = args[0] > 0 ? args[0] - 1 : 0;
            int col = args[1] > 0 ? args[1] - 1 : 0;
            //Защита от выхода за границы сетки ячеек консоли
            if (row >= t->console_rows) row = t->console_rows - 1;
            if (col >= t->console_cols) col = t->console_cols - 1;
            t->cursor_x = col * t->cell_w;
            t->cursor_y = row * t->cell_h;
            t->pending_wrap = false;   //CUP задает позицию явно
        }
        else
        {
            // \x1B[H - Перевод в начало (Home)
            t->cursor_x = 0;
            t->cursor_y = 0;
            t->pending_wrap = false;
        }
        break;
    }
    case 'J':  //Спецификатор ED (Очистка экрана)
    {
        if (arg_count > 0 && args[0] == 2)
        {
            // \x1B[2J - Полная очистка экрана и сброс курсора
            kconsole_clear_screen_to(t);
        }
        break;
    }
    case 'K':
    {
        uint32_t mode = (arg_count > 0) ? args[0] : 0;
        uint32_t row = t->cursor_y / t->cell_h;
        uint32_t start_col = (mode == 2) ? 0 : (mode == 1) ? 0 : (t->cursor_x / t->cell_w);
        uint32_t end_col   = (mode == 1) ? (t->cursor_x / t->cell_w) : t->console_cols;
        uint32_t cell_bg   = t->bg_active ? t->bgcolor : 0xFFFFFFFF;

        for (uint32_t c = start_col; c < end_col; c++)
        {
            if (row < t->console_rows)
            {
                t->matrix[row][c].codepoint = ' ';
                t->matrix[row][c].bg        = cell_bg;
                tty_mark_dirty(t, row, c);
            }
            if (console_delegated) continue;   //рисование - на оконном менеджере
            if (t->bg_active && fb && fb->fill_rect)
            {
                fb->fill_rect(c * t->cell_w, row * t->cell_h,
                              t->cell_w, t->cell_h, t->bgcolor);
            }
            else if (fb && fb->clear_tile)
            {
                fb->clear_tile(c * t->cell_w, row * t->cell_h, t->bgcolor);
            }
        }
        break;
    }
    case 'D': // Cursor Left
    {
        uint32_t n = (arg_count > 0) ? args[0] : 1;
        uint32_t cell_x = t->cursor_x / t->cell_w;
        if (cell_x >= n) cell_x -= n;
        else cell_x = 0;
        t->cursor_x = cell_x * t->cell_w;

        break;
    }
    default:
        break;
    }
}


//Преобразует строковое имя комбинации из конфига в её числовой код HOTKEY_*
//Принимает обе формы записи: "ALT_SHIFT" и "HOTKEY_ALT_SHIFT"
static uint8_t cfg_parse_hotkey(const char *name)
{
    if (!name || name[0] == '\0') return HOTKEY_ALT_SHIFT;
    const char *p = name;
    //Отбрасываем необязательный префикс HOTKEY_
    if (p[0] == 'H' && p[1] == 'O' && p[2] == 'T' && p[3] == 'K' &&
            p[4] == 'E' && p[5] == 'Y' && p[6] == '_')
    {
        p += 7;
    }
    if (strcmp(p, "NONE") == 0)       return HOTKEY_NONE;
    if (strcmp(p, "ALT_SHIFT") == 0)  return HOTKEY_ALT_SHIFT;
    if (strcmp(p, "CTRL_SHIFT") == 0) return HOTKEY_CTRL_SHIFT;
    if (strcmp(p, "ALT_ALONE") == 0)  return HOTKEY_ALT_ALONE;
    if (strcmp(p, "CAPS_LOCK") == 0)  return HOTKEY_CAPS_LOCK;
    if (strcmp(p, "CTRL_SPACE") == 0) return HOTKEY_CTRL_SPACE;
    return HOTKEY_ALT_SHIFT;
}



void kconsole_get_render_coords(uint32_t buffer_idx, uint32_t *out_x, uint32_t *out_y)
{
    if (!current_tty)
    {
        *out_x = 0;
        *out_y = 0;
        return;
    }

    uint32_t total_chars_offset = (current_tty->input_start_x / current_tty->cell_w) + buffer_idx;
    uint32_t cell_x = total_chars_offset % current_tty->console_cols;

    uint32_t cell_y = current_tty->input_start_y + (total_chars_offset / current_tty->console_cols);
    if (cell_y >= current_tty->console_rows)
    {
        cell_y = current_tty->console_rows - 1;
    }

    *out_x = cell_x * current_tty->cell_w;
    *out_y = cell_y * current_tty->cell_h;
}


//Отрисовка/восстановление одной ячейки мигающего курсора строки Ring-3.
//draw_glyph=true  - нарисовать глиф курсора (cursor_code)
//draw_glyph=false - восстановить содержимое ячейки из сетки ячеек
//В делегированном режиме глиф не рисуется:
//Курсор рисует оконный менеджер, читая позицию курсора через SYS_WM_IOCTL
static void kconsole_line_cursor_render_at(tty_t *t, uint32_t cell_x, uint32_t cell_y, bool draw_glyph)
{
    if (!t) return;
    if (cell_y >= t->console_rows) cell_y = t->console_rows - 1;
    if (cell_x >= t->console_cols) cell_x = t->console_cols - 1;
    uint32_t cx = cell_x * t->cell_w;
    uint32_t cy = cell_y * t->cell_h;

    uint32_t old_cr3;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(old_cr3));
    if (current_task && current_task->pid != 0)
    {
        __asm__ __volatile__("mov %0, %%cr3" : : "r"(current_task->page_dir_phys));
    }

    if (draw_glyph)
    {
        if (t->line_cursor_drawn &&
                (t->line_cursor_cell_x != cell_x ||
                 t->line_cursor_cell_y != cell_y))
        {
            kconsole_line_cursor_render_at(t, t->line_cursor_cell_x,
                                           t->line_cursor_cell_y, false);
        }
        if (!console_delegated && fb && fb->draw_codepoint)
        {
            fb->draw_codepoint(cx, cy, t->cursor_code, t->fgcolor);
        }
        t->line_cursor_drawn = true;
        t->line_cursor_cell_x = cell_x;
        t->line_cursor_cell_y = cell_y;
    }
    else
    {
        //Стирать есть смысл только реально нарисованный глиф
        if (!t->line_cursor_drawn) return;

        uint32_t original_char = ' ';
        uint32_t original_bg = 0xFFFFFFFF;
        uint32_t original_fg = t->fgcolor;

        if (cell_y < t->console_rows && cell_x < t->console_cols)
        {
            original_char = t->matrix[cell_y][cell_x].codepoint;
            original_bg   = t->matrix[cell_y][cell_x].bg;
            original_fg   = t->matrix[cell_y][cell_x].color;
            if (original_fg == 0) original_fg = t->fgcolor;
        }

        //Стирание по правилам консоли:
        //Активный фон - заливаем им ячейку, иначе clear_tile (возвращает на место пиксели обоев, а без обоев
        //заливает тайл цветом фона)
        if (!console_delegated && original_bg != 0xFFFFFFFF && fb && fb->fill_rect)
        {
            fb->fill_rect(cx, cy, t->cell_w, t->cell_h, original_bg);
        }
        else if (!console_delegated && fb && fb->clear_tile)
        {
            fb->clear_tile(cx, cy, t->bgcolor);
        }

        //Если в ячейке был символ текста - перерисовываем его родным цветом
        if (!console_delegated && original_char != ' ' && original_char != '\0')
        {
            if (fb && fb->draw_codepoint) fb->draw_codepoint(cx, cy, original_char, original_fg);
        }
        t->line_cursor_drawn = false;
    }

    __asm__ __volatile__("mov %0, %%cr3" : : "r"(old_cr3));
}

//Ячейка курсора строки Ring-3 по привязке и смещению внутри строки (используется и из syscalls.c - перерисовка глифа при смене cursor_code)
void kconsole_line_cursor_cell_to(tty_t *t, uint32_t *cell_x, uint32_t *cell_y)
{
    if (!t)
    {
        if (cell_x) *cell_x = 0;
        if (cell_y) *cell_y = 0;
        return;
    }
    uint32_t total_chars_offset = (t->line_anchor_x / t->cell_w) + t->line_cursor_off;
    *cell_x = total_chars_offset % t->console_cols;
    *cell_y = t->line_anchor_y + (total_chars_offset / t->console_cols);
}

void kconsole_line_cursor_cell(uint32_t *cell_x, uint32_t *cell_y)
{
    kconsole_line_cursor_cell_to(current_tty, cell_x, cell_y);
}

//Мгновенно нарисовать курсор строки Ring-3 в его текущей позиции (вызывается из SYS_TTY_LINE_EDIT после каждого изменения строки)
void kconsole_line_cursor_show_to(tty_t *t)
{
    if (!t || !t->line_edit_active) return;
    uint32_t cell_x, cell_y;
    kconsole_line_cursor_cell_to(t, &cell_x, &cell_y);
    kconsole_line_cursor_render_at(t, cell_x, cell_y, true);
}

void kconsole_line_cursor_show(void)
{
    kconsole_line_cursor_show_to(current_tty);
}

//Стереть нарисованный глиф курсора, восстановив содержимое его ячейки (вызывается при смене позиции курсора и при завершении редактирования)
void kconsole_line_cursor_hide_to(tty_t *t)
{
    if (!t || !t->line_cursor_drawn) return;
    kconsole_line_cursor_render_at(t, t->line_cursor_cell_x, t->line_cursor_cell_y, false);
}

void kconsole_line_cursor_hide(void)
{
    kconsole_line_cursor_hide_to(current_tty);
}

//Вариант для канонического редактора ядра (cooked STDIN):
//Ячейка уже пересчитана редактором от конца строки, рисуем/стираем как есть
void kconsole_line_cursor_draw_at_to(tty_t *t, uint32_t cell_x, uint32_t cell_y, bool draw_glyph)
{
    if (!t) return;
    kconsole_line_cursor_render_at(t, cell_x, cell_y, draw_glyph);
}

void kconsole_line_cursor_draw_at(uint32_t cell_x, uint32_t cell_y, bool draw_glyph)
{
    kconsole_line_cursor_draw_at_to(current_tty, cell_x, cell_y, draw_glyph);
}

void kconsole_update_cursor(void)
{
    extern volatile uint32_t tick_count;
    if (!current_tty) return;
    //Делегированный режим:
    //Мигание курсора выполняет оконный менеджер (позиция/фаза терминалов доступны через SYS_WM_IOCTL)
    if (console_delegated) return;

    if (current_tty->kernel_line_active)
    {
        //Курсор канонического редактора ядра (cooked STDIN)
        //Позиция уже лежит в kernel_cursor_row/col
        if (tick_count - current_tty->last_blink_tick >= current_tty->cursor_tick_count)
        {
            current_tty->last_blink_tick = tick_count;
            current_tty->cursor_visible = !current_tty->cursor_visible;

            int32_t row = current_tty->kernel_cursor_row;
            if (row < 0) row = 0;
            int32_t col = current_tty->kernel_cursor_col;
            if (col < 0) col = 0;
            kconsole_line_cursor_render_at(current_tty, (uint32_t)col, (uint32_t)row,
                                           current_tty->cursor_visible);
        }
        return;
    }

    if (current_tty->line_edit_active)
    {
        //Курсор редактора строки Ring-3 (Сехмет)
        //Позиция = якорь строки + смещение внутри строки (SYS_TTY_LINE_EDIT)
        if (tick_count - current_tty->last_blink_tick >= current_tty->cursor_tick_count)
        {
            current_tty->last_blink_tick = tick_count;
            current_tty->cursor_visible = !current_tty->cursor_visible;

            uint32_t cell_x, cell_y;
            kconsole_line_cursor_cell_to(current_tty, &cell_x, &cell_y);
            kconsole_line_cursor_render_at(current_tty, cell_x, cell_y, current_tty->cursor_visible);
        }
        return;
    }

    //Курсор собственного строчного редактора ядра
    if (current_tty->foreground_pid == 0 || current_tty->line_ready) return;

    if (tick_count - current_tty->last_blink_tick >= current_tty->cursor_tick_count)
    {
        current_tty->last_blink_tick = tick_count;
        current_tty->cursor_visible = !current_tty->cursor_visible;

        uint32_t cx, cy;
        kconsole_get_render_coords(current_tty->line_cursor_pos, &cx, &cy);
        kconsole_line_cursor_render_at(current_tty, cx / current_tty->cell_w,
                                       cy / current_tty->cell_h,
                                       current_tty->cursor_visible);
    }
}


void kernel_stdout_write_codepoint_to(tty_t *t, uint32_t cp, uint32_t color)
{
    if (!fb || !t) return;
    if (!t->matrix && !tty_ensure_matrix(t)) return;

    if (t->line_cursor_drawn)
    {
        kconsole_line_cursor_hide_to(t);
    }

    void sync_input_grid_down(void)
    {
        if (t->line_ready == false)
        {
            t->input_start_y++;
            if (t->input_start_y >= t->console_rows)
                t->input_start_y = t->console_rows - 1;
        }
    }

    if (cp == '\b')
    {
        //Курсор логически стоит в последней колонке (перенос отложен).
        if (t->pending_wrap)
        {
            t->pending_wrap = false;
            uint32_t pcell_x = t->cursor_x / t->cell_w;
            uint32_t pcell_y = t->cursor_y / t->cell_h;
            if (pcell_y < t->console_rows && pcell_x < t->console_cols)
            {
                t->matrix[pcell_y][pcell_x].codepoint = ' ';
                tty_mark_dirty(t, pcell_y, pcell_x);
            }
            if (!console_delegated)
            {
                if (fb && fb->clear_tile) fb->clear_tile(t->cursor_x, t->cursor_y, t->bgcolor);
                else if (fb && fb->draw_codepoint) fb->draw_codepoint(t->cursor_x, t->cursor_y, t->cursor_code, t->bgcolor);
            }
            return;
        }
        uint32_t current_row = t->cursor_y / t->cell_h;
        if (current_row > t->input_start_y)
        {
            if (t->cursor_x >= t->cell_w) t->cursor_x -= t->cell_w;
            else
            {
                t->cursor_y -= t->cell_h;
                t->cursor_x = (t->console_cols - 1) * t->cell_w;
            }
            uint32_t cell_x = t->cursor_x / t->cell_w;
            uint32_t cell_y = t->cursor_y / t->cell_h;
            if (cell_y < t->console_rows && cell_x < t->console_cols)
            {
                t->matrix[cell_y][cell_x].codepoint = ' ';
                tty_mark_dirty(t, cell_y, cell_x);
            }
            if (!console_delegated)
            {
                if (fb && fb->clear_tile) fb->clear_tile(t->cursor_x, t->cursor_y, t->bgcolor);
                else if (fb && fb->draw_codepoint) fb->draw_codepoint(t->cursor_x, t->cursor_y, t->cursor_code, t->bgcolor);
            }
        }
        else if (current_row == t->input_start_y)
        {
            if (t->cursor_x > t->input_start_x)
            {
                t->cursor_x -= t->cell_w;
                uint32_t cell_x = t->cursor_x / t->cell_w;
                uint32_t cell_y = t->cursor_y / t->cell_h;
                if (cell_y < t->console_rows && cell_x < t->console_cols)
                {
                    t->matrix[cell_y][cell_x].codepoint = ' ';
                    tty_mark_dirty(t, cell_y, cell_x);
                }
                if (!console_delegated)
                {
                    if (fb && fb->clear_tile) fb->clear_tile(t->cursor_x, t->cursor_y, t->bgcolor);
                    else if (fb && fb->draw_codepoint) fb->draw_codepoint(t->cursor_x, t->cursor_y, ' ', t->bgcolor);
                }
            }
        }
        return;
    }

    if (t->cursor_x >= (t->console_cols * t->cell_w))
    {
        t->cursor_x = 0;
        t->cursor_y += t->cell_h;
        if (t->cursor_y >= (t->console_rows * t->cell_h)) kconsole_scroll_up_to(t);
        else sync_input_grid_down();
    }

    if (cp == '\n')
    {
        t->pending_wrap = false;   //отложенный перенос поглощается реальным
        t->cursor_x = 0;
        t->cursor_y += t->cell_h;
        if (t->cursor_y >= (t->console_rows * t->cell_h)) kconsole_scroll_up_to(t);
        else sync_input_grid_down();
        return;
    }

    if (cp == '\r')
    {
        t->pending_wrap = false;
        t->cursor_x = 0;
        return;
    }

    if (cp == '\t')
    {
        t->pending_wrap = false;
        t->cursor_x += 4 * t->cell_w;
        if (t->cursor_x >= (t->console_cols * t->cell_w))
        {
            t->cursor_x = 0;
            t->cursor_y += t->cell_h;
            if (t->cursor_y >= (t->console_rows * t->cell_h)) kconsole_scroll_up_to(t);
            else sync_input_grid_down();
        }
        return;
    }

    //Реализация отложенного переноса:
    //Если предыдущий символ попал в последнюю колонку, курсор всё ещё стоит на ней.
    //Реальный перенос делаем только сейчас, когда действительно печатаем следующий символ
    if (t->pending_wrap)
    {
        t->pending_wrap = false;
        t->cursor_x = 0;
        t->cursor_y += t->cell_h;
        if (t->cursor_y >= (t->console_rows * t->cell_h)) kconsole_scroll_up_to(t);
        else sync_input_grid_down();
    }

    uint32_t cell_x = t->cursor_x / t->cell_w;
    uint32_t cell_y = t->cursor_y / t->cell_h;
    uint32_t cell_bg = t->bg_active ? t->bgcolor : 0xFFFFFFFF;

    if (cell_y < t->console_rows && cell_x < t->console_cols)
    {
        t->matrix[cell_y][cell_x].codepoint = cp;
        t->matrix[cell_y][cell_x].color = color;
        t->matrix[cell_y][cell_x].bg = cell_bg;
        tty_mark_dirty(t, cell_y, cell_x);
    }

    //Рисование (в делегированном режиме экран обновляет оконный менеджер Ring 3)
    if (!console_delegated)
    {
        //Заливка фона до глифа
        if (cell_bg != 0xFFFFFFFF && fb && fb->fill_rect)
        {
            fb->fill_rect(t->cursor_x, t->cursor_y,
                          t->cell_w, t->cell_h, cell_bg);
        }
        else if (fb && fb->clear_tile)
        {
            //Глиф печатается без заливки и ложится поверх старых пикселей ячейки.
            fb->clear_tile(t->cursor_x, t->cursor_y, t->bgcolor);
        }

        if (fb && fb->draw_codepoint)
        {
            fb->draw_codepoint(t->cursor_x, t->cursor_y, cp, color);
        }
    }
    t->cursor_x += t->cell_w;
    if (t->cursor_x >= (t->console_cols * t->cell_w))
    {
        //VT100/xterm: Курсор остается в последней колонке,
        //перенос откладывается до печати следующего символа.
        t->cursor_x -= t->cell_w;
        t->pending_wrap = true;
    }
}

//Ядро пишет в текущий (отображаемый) терминал - kprintf и системные сообщения
void kernel_stdout_write_codepoint(uint32_t cp, uint32_t color)
{
    kernel_stdout_write_codepoint_to(current_tty, cp, color);
}




void kernel_stdout_write_char_to(tty_t *t, char c, uint32_t color)
{
    if (!fb || !t) return;
    uint8_t b = (uint8_t)c;

    //ANSI state machine - байтовый, как и раньше (состояние - в tty)
    if (t->ansi_state == ANSI_STATE_NORMAL)
    {
        if (b == 0x1B)
        {
            t->utf8_need = 0;
            t->ansi_state = ANSI_STATE_ESC;
            return;
        }
    }
    else if (t->ansi_state == ANSI_STATE_ESC)
    {
        if (b == '[')
        {
            t->ansi_state = ANSI_STATE_CSI;
            t->ansi_buf_idx = 0;
            return;
        }
        else
        {
            t->ansi_state = ANSI_STATE_NORMAL;
        }
    }
    else if (t->ansi_state == ANSI_STATE_CSI)
    {
        if ((b >= '0' && b <= '9') || b == ';')
        {
            if (t->ansi_buf_idx < ANSI_BUF_SIZE - 1) t->ansi_buf[t->ansi_buf_idx++] = b;
            return;
        }
        if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z'))
        {
            parse_and_execute_ansi(t, b);
            t->ansi_state = ANSI_STATE_NORMAL;
            return;
        }
        t->ansi_state = ANSI_STATE_NORMAL;
        return;
    }

    //UTF-8 декодирование (состояние - в tty)
    uint32_t cp = utf8_feed_byte(t, b);
    if (cp == 0) return;  //Ещё не собрано

    kernel_stdout_write_codepoint_to(t, cp, color);
}

//Вывод в текущий (отображаемый) терминал: kprintf и внутренние сообщения ядра
void kernel_stdout_write_char(char c, uint32_t color)
{
    kernel_stdout_write_char_to(current_tty, c, color);
}



void kconsole_clear_current_line(void)
{
    if (!fb || !current_tty) return;
    if (!current_tty->matrix && !tty_ensure_matrix(current_tty)) return;
    uint32_t bg_color = current_tty->bgcolor;

    uint32_t current_row = current_tty->cursor_y / current_tty->cell_h;
    for (uint32_t c = 0; c < current_tty->console_cols; c++)
    {
        if (current_row < current_tty->console_rows)
        {
            current_tty->matrix[current_row][c].codepoint = ' ';
            tty_mark_dirty(current_tty, current_row, c);
        }
        if (console_delegated) continue;   //Рисование - на оконном менеджере
        if (fb && fb->clear_tile)
        {
            fb->clear_tile(c * current_tty->cell_w, current_tty->cursor_y, bg_color);
        }
        else
        {
            fb->draw_codepoint(c * current_tty->cell_w, current_tty->cursor_y, current_tty->cursor_code, bg_color);
        }
    }
}


void kconsole_scroll_up_to(tty_t *t)
{
    if (!t) return;
    if (!t->matrix && !tty_ensure_matrix(t)) return;

    for (uint32_t r = 0; r < t->console_rows - 1; r++)
    {
        for (uint32_t c = 0; c < t->console_cols; c++)
        {
            t->matrix[r][c] = t->matrix[r + 1][c];
        }
    }
    for (uint32_t c = 0; c < t->console_cols; c++)
    {
        t->matrix[t->console_rows - 1][c].codepoint = ' ';
        t->matrix[t->console_rows - 1][c].color = t->fgcolor;
        t->matrix[t->console_rows - 1][c].bg = 0xFFFFFFFF;
    }
    //Сетка сдвинулась целиком - в делегированном режиме WM перерисует
    //окно по полному прямоугольнику перерисовки (пиксельного скролла у него нет)
    tty_mark_dirty_all(t);

    if (console_delegated)
    {
        //Делегированный режим:
        //Пиксельный скролл экрана выполняет оконный менеджер (или перерисовывает окно по изменению сетки)
    }
    else
    {
        bool has_wp = (fb && fb->has_wallpaper && fb->has_wallpaper());
        if (fb && fb->scroll_up && !has_wp)
        {
            fb->scroll_up(0, t->console_rows * t->cell_h, t->cell_h);
        }
        else
        {
            kconsole_redraw_screen();
        }
    }
    if (t->input_start_y > 0)
    {
        t->input_start_y--;
    }

    if (t->line_edit_active && t->line_anchor_y > 0)
    {
        t->line_anchor_y--;
    }

    if (t->line_cursor_drawn && t->line_cursor_cell_y > 0)
    {
        t->line_cursor_cell_y--;
    }

    if (t->kernel_line_active)
    {
        if (t->kernel_cursor_row > 0) t->kernel_cursor_row--;
        if (t->kernel_end_row   > 0) t->kernel_end_row--;
    }

    t->cursor_y = (t->console_rows - 1) * t->cell_h;
    t->pending_wrap = false;   //после скролла перенос уже состоялся
}

void kconsole_scroll_up(void)
{
    kconsole_scroll_up_to(current_tty);
}


void kconsole_redraw_screen(void)
{
    if (!fb || !fb->clear || !fb->draw_codepoint || !current_tty) return;
    if (!current_tty->matrix) return;
    //Делегированный режим:
    //Экран принадлежит оконному менеджеру Ring 3, ядро ничего не рисует.
    //Состояние курсора сбрасываем по-прежнему
    if (console_delegated)
    {
        current_tty->line_cursor_drawn = false;
        return;
    }

    fb->clear(console_bgcolor);

    for (uint32_t r = 0; r < current_tty->console_rows; r++)
    {
        uint32_t pixel_y = r * current_tty->cell_h;
        for (uint32_t c = 0; c < current_tty->console_cols; c++)
        {
            uint32_t pixel_x = c * current_tty->cell_w;
            uint32_t ch      = current_tty->matrix[r][c].codepoint;
            uint32_t cell_bg = current_tty->matrix[r][c].bg;

            if (cell_bg != 0xFFFFFFFF && fb->fill_rect)                 // ←
            {
                fb->fill_rect(pixel_x, pixel_y,
                              current_tty->cell_w, current_tty->cell_h, cell_bg);
            }
            if (ch != ' ' && ch != 0)
            {
                fb->draw_codepoint(pixel_x, pixel_y, ch, current_tty->matrix[r][c].color);
            }
        }
    }

    current_tty->line_cursor_drawn = false;
}


uint32_t kconsole_get_char_at(uint32_t col, uint32_t row)
{
    if (!current_tty || !current_tty->matrix ||
        col >= current_tty->console_cols || row >= current_tty->console_rows) return 0;
    return current_tty->matrix[row][col].codepoint;
}


void kconsole_clear_screen_to(tty_t *t)
{
    if (!fb || !t) return;
    if (!t->matrix && !tty_ensure_matrix(t)) return;
    load_screen_can_paint = false;

    uint32_t cell_bg = t->bg_active ? t->bgcolor : 0xFFFFFFFF;
    for (uint32_t r = 0; r < t->console_rows; r++)
    {
        for (uint32_t c = 0; c < t->console_cols; c++)
        {
            t->matrix[r][c].codepoint = ' ';
            t->matrix[r][c].color     = t->fgcolor;
            t->matrix[r][c].bg        = cell_bg;
        }
    }
    tty_mark_dirty_all(t);
    t->cursor_x = 0;
    t->cursor_y = 0;
    t->input_start_x = 0;
    t->input_start_y = 0;
    t->line_cursor_pos = 0;
    t->pending_wrap = false;

    if (!console_delegated)
    {
        if (t->bg_active && fb->fill_rect)
        {
            //Заливаем по фактическим размерам текущего режима графического слоя:
            //bootinfo описывает только загрузочный режим и после смены
            //разрешения на ходу (SYS_GRAPH_INFO, GRAPH_INFO_SET_MODE) устаревает
            uint32_t w = boot_info ? boot_info->width : 0;
            uint32_t h = boot_info ? boot_info->height : 0;
            gr_mode_info_t m;
            if (gr_get_current_mode(&m) == GR_OK)
            {
                w = m.xres;
                h = m.yres;
            }
            fb->fill_rect(0, 0, w, h, t->bgcolor);
        }
        else
        {
            fb->clear(t->bgcolor);
        }
    }

    t->cursor_visible = true;
    t->last_blink_tick = tick_count;
    load_screen_can_paint = true;
}

//Ядро чистит текущий (отображаемый) терминал
void kconsole_clear_screen(void)
{
    kconsole_clear_screen_to(current_tty);
}


//printf для ядра
void kprintf(const char *format, ...)
{
    if (!format) return;

    __builtin_va_list args;
    __builtin_va_start(args, format);

    const char *ptr = format;
    while (*ptr != '\0')
    {
        if (*ptr == '%')
        {
            ptr++;
            if (*ptr == 'c')
            {
                char char_val = (char)__builtin_va_arg(args, int);
                kernel_stdout_write_char(char_val, console_fgcolor);
            }
            else if (*ptr == 's')
            {
                const char *str_val = __builtin_va_arg(args, const char *);
                if (str_val)
                {
                    while (*str_val != '\0')
                    {
                        kernel_stdout_write_char(*str_val, console_fgcolor);
                        str_val++;
                    }
                }
                else
                {
                    const char *null_str = "(null)";
                    while (*null_str != '\0')
                    {
                        kernel_stdout_write_char(*null_str, console_fgcolor);
                        null_str++;
                    }
                }
            }
            else if (*ptr == 'd' || *ptr == 'x' || *ptr == 'p')
            {
                uint32_t num_val = __builtin_va_arg(args, uint32_t);
                char num_buf[32];
                int i = 0;
                uint32_t temp = num_val;
                int base = (*ptr == 'x' || *ptr == 'p') ? 16 : 10;

                if (*ptr == 'p')
                {
                    kernel_stdout_write_char('0', console_fgcolor);
                    kernel_stdout_write_char('x', console_fgcolor);
                }

                if (temp == 0) num_buf[i++] = '0';
                while (temp > 0)
                {
                    int r = temp % base;
                    num_buf[i++] = (r < 10) ? (r + '0') : (r - 10 + 'A');
                    temp /= base;
                }

                for (int j = i - 1; j >= 0; j--)
                {
                    kernel_stdout_write_char(num_buf[j], console_fgcolor);
                }
            }
        }
        else
        {
            kernel_stdout_write_char(*ptr, console_fgcolor);
        }
        ptr++;
    }
    __builtin_va_end(args);
}



void kconsole_init(void)
{
    if(fb)
    {
        fb->set_bg(console_bgcolor);
        fb->set_fg(console_fgcolor);
        load_screen_can_paint = false;
        fb->clear(console_bgcolor);
        load_screen_can_paint = true;
    }

    for (int t = 0; t < TTY_TERMINALS_COUNT; t++)
    {
        tty_terminals[t].id = t;
        tty_terminals[t].copied_bytes = 0;
        tty_terminals[t].line_ready = false;
        tty_terminals[t].input_start_x = 0;
        tty_terminals[t].input_start_y = 0;
        tty_terminals[t].cursor_x = 0;
        tty_terminals[t].cursor_y = 0;
        tty_terminals[t].foreground_pid = 0;
        //Сессия терминала: До входа через login пользователя нет
        tty_terminals[t].session_uid = UID_NOBODY;
        tty_terminals[t].session_gid = UID_NOBODY;
        tty_terminals[t].session_su  = 0;
        tty_terminals[t].cursor_tick_count = MAX_CURSOR_TICK_COUNT;
        tty_terminals[t].line_cursor_pos = 0;
        tty_terminals[t].line_edit_active = false;
        tty_terminals[t].line_anchor_x = 0;
        tty_terminals[t].line_anchor_y = 0;
        tty_terminals[t].line_cursor_off = 0;
        tty_terminals[t].line_cursor_drawn = false;
        tty_terminals[t].line_cursor_cell_x = 0;
        tty_terminals[t].line_cursor_cell_y = 0;
        tty_terminals[t].kernel_line_active = false;
        tty_terminals[t].kernel_cursor_row = 0;
        tty_terminals[t].kernel_cursor_col = 0;
        tty_terminals[t].kernel_end_row = 0;
        tty_terminals[t].kernel_end_col = 0;
        tty_terminals[t].line_sent_bytes = 0;
        tty_terminals[t].kernel_ctrl_down = false;
        tty_terminals[t].kernel_e0_prefix = false;
        tty_terminals[t].cursor_visible = false;
        tty_terminals[t].last_blink_tick = 0;
        tty_terminals[t].cursor_code = DEFAULT_CURSOR_CODEPOINT; // 0x2588
        tty_terminals[t].active_layout = 0;
        tty_terminals[t].console_cols = CONSOLE_COLS;
        tty_terminals[t].console_rows = CONSOLE_ROWS;
        tty_terminals[t].cell_w = 8;
        tty_terminals[t].cell_h = LINE_HEIGHT;

        //=== Оконный фундамент: пер-tty состояние ===
        //Дефолтная палитра из boot.cfg - стартовое SGR-состояние каждого tty
        tty_terminals[t].fgcolor = console_fgcolor;
        tty_terminals[t].bgcolor = console_bgcolor;
        tty_terminals[t].bg_active = false;
        tty_terminals[t].ansi_state = ANSI_STATE_NORMAL;
        for (int i = 0; i < ANSI_BUF_SIZE; i++) tty_terminals[t].ansi_buf[i] = 0;
        tty_terminals[t].ansi_buf_idx = 0;
        tty_terminals[t].utf8_acc = 0;
        tty_terminals[t].utf8_min = 0;
        tty_terminals[t].utf8_need = 0;
        //Пер-tty очередь клавиатуры - пустая
        tty_terminals[t].kbd_head = 0;
        tty_terminals[t].kbd_tail = 0;
        tty_terminals[t].kbd_press_count = 0;
        //Сетка ленивая: Выделяем только слоту 0 (системная консоль).
        //Слоты окон выделятся при первом выводе в них
        tty_terminals[t].matrix = nullptr;
        tty_terminals[t].matrix_alloc = false;
        //Оконный фундамент: слоты окон закрыты, прямоугольник перерисовки пуст
        tty_terminals[t].wm_open = false;
        tty_terminals[t].dirty_generation = 0;
        tty_terminals[t].dirty_any = false;
        tty_terminals[t].dirty_row0 = 0;
        tty_terminals[t].dirty_col0 = 0;
        tty_terminals[t].dirty_row1 = 0;
        tty_terminals[t].dirty_col1 = 0;

        for (int i = 0; i < LINE_BUFFER_SIZE; i++)
        {
            tty_terminals[t].line_buffer[i] = 0;
        }
    }

    //Системная консоль существует всегда - сетка нужна сразу
    tty_ensure_matrix(&tty_terminals[0]);
    current_tty = &tty_terminals[0];
}

//Состояние сессии терминала (Unix DAC):
//true, если на терминале id выполнен вход.
//SYS_LOGIN заполняет session_uid/gid/su, kernel_init_thread опрашивает это,
//чтобы продолжить загрузку userspace (shell/autostart) уже под юзером
bool kconsole_tty_logged_in(uint32_t id, uint32_t *out_uid, uint32_t *out_gid, uint32_t *out_su)
{
    if (id >= TTY_TERMINALS_COUNT) return false;
    tty_t *tty = &tty_terminals[id];
    if (tty->session_uid == UID_NOBODY) return false;

    if (out_uid) *out_uid = tty->session_uid;
    if (out_gid) *out_gid = tty->session_gid;
    if (out_su)  *out_su  = tty->session_su;
    return true;
}


void kconsole_reconfigure(cfg_file_t *cfg)
{
    if (!cfg)
    {
        //kprintf("[ACPI] Warning: boot.cfg not found, keeping fallback theme.\n");
        return;
    }
    //Вычитываем шестнадцатеричные палитры из секции [console] с использованием config
    uint32_t new_bg = cfg_read_hex(cfg, "console", "bgcolor", console_bgcolor);
    uint32_t new_fg = cfg_read_hex(cfg, "console", "fgcolor", console_fgcolor);
    console_bgcolor = new_bg;
    console_fgcolor = new_fg;



    char hotkey_name[32] = {0};
    cfg_read_string(cfg, "console", "layout_change_keys", "HOTKEY_ALT_SHIFT", hotkey_name, 32);
    locale_hotkey = cfg_parse_hotkey(hotkey_name);
    //kprintf("[HOTKEY] loaded: %s (%d)\n", hotkey_name, locale_hotkey);
    //При загрузке ядра активной становится первая зарегистрированная локаль ("en" из font_vga_init),
    //находим её индекс в пуле и выставляем всем консолям TTY как стартовый
    const locale_t *active = locale_get_active();
    if (active)
    {
        for (int t = 0; t < TTY_TERMINALS_COUNT; t++)
        {
            for (uint8_t i = 0; i < LOCALE_POOL_MAX; i++)
            {
                const locale_t *l = locale_get_by_index(i);
                if (!l) continue;
                //Сравниваем по строковому коду локали, а не по указателю
                const char *a = l->code;
                const char *b = active->code;
                while (*a && *a == *b)
                {
                    a++;
                    b++;
                }
                if (*a == *b)
                {
                    tty_terminals[t].active_layout = i;
                    uint32_t cw = active->font->cell_width;
                    uint32_t ch = active->font->cell_height;
                    if (cw == 0) cw = LINE_HEIGHT;
                    if (ch == 0) ch = LINE_HEIGHT;
                    uint32_t cols = (uint32_t)boot_info->width  / cw;
                    uint32_t rows = (uint32_t)boot_info->height / ch;
                    if (cols > CONSOLE_COLS) cols = CONSOLE_COLS;
                    if (rows > CONSOLE_ROWS) rows = CONSOLE_ROWS;
                    if (cols == 0) cols = 1;
                    if (rows == 0) rows = 1;
                    tty_terminals[t].console_cols = cols;
                    tty_terminals[t].console_rows = rows;
                    tty_terminals[t].cell_w = cw;
                    tty_terminals[t].cell_h = ch;
                    break;
                }
            }
        }
    }

    if (fb)
    {
        //Прописываем новые цвета низкоуровневому видеоадаптеру
        fb->set_bg(console_bgcolor);
        fb->set_fg(console_fgcolor);
        //Новые дефолты - стартовым SGR-цветам всех tty (приложения еще не
        //запущены, переопределений SGR нет)
        for (int t = 0; t < TTY_TERMINALS_COUNT; t++)
        {
            tty_terminals[t].fgcolor = console_fgcolor;
            tty_terminals[t].bgcolor = console_bgcolor;
        }
        //Накатываем новые цвета текстовых символов на сетку системной консоли
        if (tty_terminals[0].matrix)
        {
            for (uint32_t r = 0; r < tty_terminals[0].console_rows; r++)
            {
                for (uint32_t c = 0; c < tty_terminals[0].console_cols; c++)
                {
                    tty_terminals[0].matrix[r][c].color = console_fgcolor;
                }
            }
        }
        //Перекрашиваем экран целиком новым цветом фона
        kconsole_clear_screen();
        //kprintf("[ACPI] Display reconfigured dynamically. Theme applied successfully.\n");
    }
}


//Пересчет геометрии консолей под текущий режим графического слоя.
//Вызывается после смены видеорежима на ходу (SYS_GRAPH_INFO, op GRAPH_INFO_SET_MODE).
//Размеры окна считаются из gr_cur_mode, а не из bootinfo
void kconsole_mode_changed(void)
{
    uint32_t w = boot_info ? boot_info->width : 0;
    uint32_t h = boot_info ? boot_info->height : 0;
    gr_mode_info_t m;
    if (gr_get_current_mode(&m) == GR_OK)
    {
        w = m.xres;
        h = m.yres;
    }
    if (w == 0 || h == 0) return;

    //com_puts("[KCON] mode changed to ");
    //com_puthex(w);
    //com_puts("x");
    //com_puthex(h);
    //com_puts("\n");

    for (int t = 0; t < TTY_TERMINALS_COUNT; t++)
    {
        //Размер ячейки берется из шрифта активной локали, проставленный при инициализации/переконфигурации
        uint32_t cw = (tty_terminals[t].cell_w != 0) ? tty_terminals[t].cell_w : 8;
        uint32_t ch = (tty_terminals[t].cell_h != 0) ? tty_terminals[t].cell_h : LINE_HEIGHT;
        uint32_t cols = w / cw;
        uint32_t rows = h / ch;
        if (cols > CONSOLE_COLS) cols = CONSOLE_COLS;
        if (rows > CONSOLE_ROWS) rows = CONSOLE_ROWS;
        if (cols == 0) cols = 1;
        if (rows == 0) rows = 1;
        tty_terminals[t].console_cols = cols;
        tty_terminals[t].console_rows = rows;

        //Сброс позиций вывода и редакторов строк - содержимое набранных строк не сохраняем,
        //после смены разрешения экран все равно чист
        tty_terminals[t].cursor_x = 0;
        tty_terminals[t].cursor_y = 0;
        tty_terminals[t].input_start_x = 0;
        tty_terminals[t].input_start_y = 0;
        tty_terminals[t].line_cursor_pos = 0;
        tty_terminals[t].line_edit_active = false;
        tty_terminals[t].line_cursor_drawn = false;
        tty_terminals[t].kernel_line_active = false;
    }

    //Делегированный режим:
    //Экран перерисовывает оконный менеджер, ядро молча пересчитывает геометрию
    if (console_delegated) return;
    kconsole_clear_screen();
    //com_puts("[KCON] mode change done\n");
}



