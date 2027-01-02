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

//utty.h - библиотека оконного менеджера (Ring 3):
//Обертки SYS_WM_IOCTL.
//ABI (оп-коды WM_OP_*, структуры wm_*) - в wm_ioctl_op.h.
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

//Открыть терминал окна. tty_id = WM_TTY_AUTO - нижний свободный слот.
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

//Задать таблицу глобальных хоткеев (count <= WM_HOTKEY_MAX, 0 = очистить).
//Совпавшие события ядро кладет в stdin WM (читать в TTY_KBD_RAW через u_read_scancode)
int utty_hotkey_set(const uint32_t *events, uint32_t count);

//Растеризация региона сетки терминала в пиксели экрана
int utty_tty_blit(uint32_t tty_id, uint32_t row, uint32_t col,
                  uint32_t rows, uint32_t cols,
                  uint32_t x, uint32_t y, uint32_t fill_color);

//Состояние терминала (геометрия, курсор, версия и прямоугольник перерисовки).
//reset_bbox != 0 - сбросить прямоугольник перерисовки после чтения.
//0 = успех
int utty_tty_query(uint32_t tty_id, uint32_t reset_bbox, wm_tty_info_t *out);

//Копия ячеек сетки наружу (для собственной растеризации WM).
//>= 0 = сколько ячеек скопировано,
//< 0 = WM_ERR_*
int utty_tty_get_cells(uint32_t tty_id, uint32_t row, uint32_t col,
                       uint32_t rows, uint32_t cols,
                       wm_cell_t *cells, uint32_t max_cells);

//=== Разделяемая сетка терминала ===
//wm_tty_info_t.sh_va (из utty_tty_query):
//база окна заголовка+сетки в Ring 3, замаплена ядром только для чтения в каталог WM.
//0 - разделяемой сетки нет (старое ядро / слот 0 / не хватило страниц):
//Ячейки - через utty_tty_get_cells, состояние - через utty_tty_query
//Заголовок сетки слота (магия, геометрия, курсор, тик, версия)
const wm_tty_shdr_t *utty_tty_shdr(uint32_t sh_va);

//Ячейки сетки (заголовок + WM_TTY_SH_PAGE), строка r - r * shdr->stride ячеек,
//читать видимые [0..cols] - ячейки за видимой геометрией не определены
const wm_cell_t *utty_tty_sh_cells(uint32_t sh_va);

//Запуск процесса в терминале окна. >= 0 = pid, < 0 = WM_ERR_*
int utty_tty_spawn(uint32_t tty_id, const char *path, const char *cmdline);

//=== GUI-слоты: Канал канвасов "клиент -> WM" ===
//Клиент рисует окно в собственный канвас (ugui) и выкладывает его в GUI-слот.
//chorus композирует слоты как окна. Работает только под зарегистрированным WM.
//
//Разделяемый канвас:
//Cлот открывается с want_sh, и ядро мапит окно слота (заголовок wm_gui_shdr_t + канвас)
//в адресное пространство задачи-клиенту и WM в одно и то же VA
//(utty_win_open/utty_win_query отдают sh_va).
//- utty_win_put копирует регион канваса в отображенную копию и взводит
//  bbox/версию в заголовке (ядерный WIN_PUT остался фолбэком для ядерного буфера).
//- utty_win_get_events читает ринг заголовка.
//- WM (chorus) читает канвас и пишет события напрямую (utty_sh_canvas / utty_sh_ev_push, отметка изменений - utty_sh_mark).

//Открыть GUI-слот (контент w x h пикселей). title - заголовок окна (NULL = имя процесса).
//На выходе win_id и cpp (байт на пиксель, native формат экрана - канвас клиента обязан совпадать с ним).
//0 = успех
int utty_win_open(uint32_t w, uint32_t h, const char *title,
                  uint32_t *win_id, uint32_t *cpp);

//Закрыть GUI-слот (при смерти владельца закрывается сам). 0 = успех
int utty_win_close(uint32_t win_id);

//Выложить регион [x,y,w,h] контента из канваса (pitch в байтах) в слот.
//0 = успех
int utty_win_put(uint32_t win_id, uint32_t x, uint32_t y,
                 uint32_t w, uint32_t h, uint32_t pitch, const void *pix);

//Копия региона контента слота в буфер (использует WM).
//0 = успех
int utty_win_get(uint32_t win_id, uint32_t x, uint32_t y,
                 uint32_t w, uint32_t h, uint32_t pitch, void *pix);

//Состояние GUI-слота. reset_bbox - сбросить bbox после чтения (для WM).
//0 = успех (out->state = 1, слот открыт, 0 - слота нет)
int utty_win_query(uint32_t win_id, uint32_t reset_bbox, wm_win_info_arg_t *out);

//Положить события в кольцо окна (использует WM). >= 0 = сколько положено
int utty_win_push_events(uint32_t win_id, const uint32_t *events, uint32_t count);

//Прочитать события окна. >= 0 = сколько прочитано
int utty_win_get_events(uint32_t win_id, uint32_t *events, uint32_t max);

//Изменить размер контента GUI-слота (использует WM, клиент узнает размер через utty_win_query).
//0 = успех
int utty_win_resize(uint32_t win_id, uint32_t w, uint32_t h);

//Сводка всех GUI-слотов одним вызовом (использует WM).
//out->win[i] - слот win_id = i + 1 (state = 0 - слота нет).
//reset_bbox != 0 - поглотить bbox всех открытых слотов после чтения.
//0 = успех
int utty_win_scan(uint32_t reset_bbox, wm_win_scan_arg_t *out);

//Изменить размер консоли терминала окна в знакоместах (использует WM,
//матрица всегда CONSOLE_COLS x CONSOLE_ROWS - меняется видимый размер).
//0 = успех
int utty_tty_resize(uint32_t tty_id, uint32_t cols, uint32_t rows);

//Прямой LFB (фаза B): Видеопамять текущего режима в Ring 3 (использует WM).
//out: va (0 = отображения нет - вывод через SYS_FB_BLIT), pitch, w, h, cpp.
//После успешного va != 0 WM пишет регионы в LFB сам
//(строки адресуются pitch'ом), SYS_FB_BLIT больше не нужен.
//Повторный вызов переотображает окно под текущий режим.
//0 = вызов прошел (va может быть 0 - фолбэк)
int utty_fb_map(wm_fb_map_arg_t *out);

//Разделяемая мышь:
//Страница состояния курсора в Ring 3 (использует WM).
//out: sh_va (0 = отображения нет - опрос через SYS_MOUSE_POLL, как до фазы D),
//scr_w, scr_h.
//Ядро публикует x/y/buttons в заголовок (wm_mouse_shdr_t) по тику таймера
//0 = вызов прошел (sh_va может быть 0 - фолбэк)
int utty_mouse_map(wm_mouse_map_arg_t *out);

//Разделяемая клавиатура WM:
//Страница-зеркало очереди клавиатуры tty WM (wm_kbd_shdr_t).
//Ядро обновляет press_count/head/tail при каждом изменении очереди.
//out: sh_va (0 = отображения нет - опрос SYS_KBD_HIT, как раньше).
//Читатель зовет SYS_KBD_HIT/SYS_KBD_GET только при press_count != 0
int utty_kbd_map(wm_kbd_map_arg_t *out);

//Разделяемая сводка GUI-слотов:
//Страница-зеркало структурного состояния слотов (wm_state_shdr_t, поколение + снимок).
//out: sh_va (0 = нет - опрос WIN_SCAN).
//Читатель зовет WIN_SCAN только при смене поколения или при наличии открытых legacy-слотов (kernbuf)
int utty_state_map(wm_state_map_arg_t *out);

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

//=== Разделяемый канвас: Хелперы заголовка ===
//Жив ли слот (magic и геометрия совпадают)?
//Вызывается до каждого прямого обращения к заголовку/канвасу:
//После закрытия слота его страницы лежат в буфере отложенного освобождения ядра
//и могут быть переиспользованы - magic/геометрия отсеют
static inline int utty_sh_alive(uint32_t sh_va, uint32_t w, uint32_t h, uint32_t cpp)
{
    wm_gui_shdr_t *sh = (wm_gui_shdr_t *)sh_va;
    return sh_va != 0 &&
           sh->magic == WM_GUI_SH_MAGIC &&
           sh->w == w && sh->h == h && sh->cpp == cpp;
}

//Канвас слота (после utty_sh_alive)
static inline uint8_t *utty_sh_canvas(uint32_t sh_va)
{
    return (uint8_t *)(sh_va + WM_GUI_SH_CANVAS_OFF);
}

//Отметить регион измененным.
//Порядок seqlock: пиксели (уже записаны в канвас), затем bbox, последним версия
static inline void utty_sh_mark(uint32_t sh_va, uint32_t x, uint32_t y,
                                uint32_t w, uint32_t h)
{
    wm_gui_shdr_t *sh = (wm_gui_shdr_t *)sh_va;
    if (x >= sh->w || y >= sh->h) return;
    if (x + w > sh->w) w = sh->w - x;
    if (y + h > sh->h) h = sh->h - y;
    if (w == 0 || h == 0) return;
    uint32_t x1 = x + w - 1;
    uint32_t y1 = y + h - 1;
    if (sh->bbox_w == 0 || sh->bbox_h == 0)
    {
        sh->bbox_x = x;
        sh->bbox_y = y;
        sh->bbox_w = w;
        sh->bbox_h = h;
    }
    else
    {
        uint32_t bx1 = sh->bbox_x + sh->bbox_w - 1;
        uint32_t by1 = sh->bbox_y + sh->bbox_h - 1;
        if (x < sh->bbox_x) sh->bbox_x = x;
        if (y < sh->bbox_y) sh->bbox_y = y;
        if (x1 > bx1) bx1 = x1;
        if (y1 > by1) by1 = y1;
        sh->bbox_w = bx1 - sh->bbox_x + 1;
        sh->bbox_h = by1 - sh->bbox_y + 1;
    }
    sh->dirty_generation++;
}

//Положить событие в ринг заголовка (использует WM).
//1 = положено,
//0 = кольцо полно
static inline int utty_sh_ev_push(uint32_t sh_va, uint32_t ev)
{
    wm_gui_shdr_t *sh = (wm_gui_shdr_t *)sh_va;
    uint32_t next = (sh->ev_head + 1) % WM_GUI_EV_RING;
    if (next == sh->ev_tail) return 0;
    sh->ev[sh->ev_head] = ev;
    sh->ev_head = next;
    return 1;
}

#endif
