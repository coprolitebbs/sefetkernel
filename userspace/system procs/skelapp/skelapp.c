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

//skelapp - скелет приложения для оконного менеджера chorus.

//Демонстрирует каркас GUI-приложения SefetOS на библиотеке ugui:
//- собственный канвас (ugui_canvas_t) и атласы из /config/wm/config.cfg.
//- декор окна рисует сам клиент (ugui_window: Заголовок, кнопка close).
//- элементы: Подписи, edit-поле, checkbox, кнопки.
//- привязка функций к элементам: Коллбеки on_btn_greet/on_btn_clear/
//  on_check_toggle/on_close, вызываемые из цикла событий.
//- фокус по клику и TAB, ввод текста (raw-сканкоды + SYS_LOCALE_GET_KEYMAP),
//- частичная перерисовка (полный кадр - при старте и по dirty-флагам).

//Модель работы с экраном: Два режима, все обращения к экрану сосредоточены в
//skel_render()/skel_render_partial()/skel_blit() - логика (виджеты/коллбеки) общая.
//- Под оконным менеджером (chorus): Канал канвасов "клиент -> WM" (WM_OP_WIN_*).
//  Приложение открывает GUI-слот (utty_win_open), рисует клиентскую область окна
//  (декор - заголовок/рамка/кнопки - рисует chorus) в канвас контента 272x146 и выкладывает
//  его в слот (utty_win_put).
//  Мышь/фокус приходят событиями из кольца слота (utty_win_get_events),
//  клавиатура - из tty (фокус окна chorus доставляет в tty клиента).
//  Смерть процесса закрывает слот - chorus закрывает окно.
//- Без WM (консоль): Канвас на весь экран, выкладка через SYS_FB_BLIT,
//  декор окна рисует сам клиент (ugui_window), мышь через u_mouse_poll.

//Окно демонстрирует:
//  Имя:      [edit-поле]
//  [x] Приветствовать по имени       (checkbox)
//  [ Поздороваться ] [ Очистить ]    (кнопки с коллбеками)
//  сообщение и счетчик нажатий       (labels)

#include "../../include/ustd.h"
#include "../../include/uconfig.h"
#include "../../include/fileattrs.h"
#include "../../include/uimage.h"      //get_fb_info
#include "../../include/ugui.h"
#include "../../include/mouse.h"
#include "../../include/utty.h"        //utty_wm_active: экран занят WM?
#include "../../include/syscall.h"     //TTY_KBD_RAW
#include "../../../include-kernel/lib.h"

//--- Конфиг WM (пути атласов) ---

#define WM_CFG_PATH        "/config/wm/config.cfg"
#define ATLAS_DEFAULT      "/config/wm/img/wmatlas.png"
#define CURSORS_DEFAULT    "/config/wm/img/wmcursors.png"

//--- GUI-режим (канал клиент -> WM) ---

//Контент GUI-окна: Клиентская область chorus-окна 280x172 (декор 8x26 рисует WM)
#define SK_GUI_W           272
#define SK_GUI_H           146
//Цвет клиентской обласи PANEL (совпадает с атласом) - фон контента
#define SK_FACE_BG         0x00C6C6C6
//Смещение клиенсткой области окна от левого верха окна в прямом режиме (1px рамка +
//заголовок 18 + 3px фаска PANEL)
#define SK_FACE_DX         4
#define SK_FACE_DY         22

//--- Состояние интерфейса ---

//Фокус: 0 = edit, 1 = checkbox, 2 = "Поздороваться", 3 = "Очистить"
#define FOCUS_EDIT    0
#define FOCUS_CHECK   1
#define FOCUS_GREET   2
#define FOCUS_CLEAR   3
#define FOCUS_COUNT   4

#define MAX_NAME      40       //байт UTF-8 в edit-поле
#define MAX_GLYPHS    20

typedef struct
{
    ugui_canvas_t    canvas;
    ugui_atlas_img_t atlas;
    ugui_atlas_img_t cursors;
    uint32_t scr_w, scr_h;
    int32_t  win_x, win_y, win_w, win_h;
    //Виджеты (абсолютные координаты канваса)
    ugui_rect_t ed_name, cb_greet, btn_greet, btn_clear;
    //Состояние
    char     name[MAX_NAME];
    uint32_t caret;                //каретка edit в глифах
    int      greet_on;             //checkbox
    int      focus;
    int      btn_state[2];         //UGUI_STATE_* двух кнопок
    char     msg[80];
    uint32_t msg_color;
    uint32_t click_count;
    bool     dirty;                //полный кадр
    bool     dirty_ed;
    bool     dirty_check;
    bool     dirty_btn[2];
    bool     dirty_msg;
    bool     have_mouse;
    //Мышь (в GUI-режиме - координаты контента из событий WM)
    int16_t  mouse_x, mouse_y;
    uint8_t  last_buttons;
    //Режим экрана: 1 - GUI-окно под WM (канал клиент -> WM), 0 - весь экран
    int      gui;
    uint32_t win_id;               //GUI-слот (GUI-режим)
    //Кнопка close заголовка окна (только прямой режим): Нажатие/отпускание/закрытие
    bool     tb_pressed;
    bool     tb_closed;
} skel_ui_t;

static skel_ui_t ui;

//=== Хелперы ===

static bool pt_in(const ugui_rect_t *r, int16_t x, int16_t y)
{
    return (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h);
}

//Левый верх клиентской области окна в координатах канваса (В GUI-режиме Канвас и есть клиентская область)
static int32_t skel_bx(void)
{
    return ui.gui ? 0 : (ui.win_x + SK_FACE_DX);
}

static int32_t skel_by(void)
{
    return ui.gui ? 0 : (ui.win_y + SK_FACE_DY);
}

//Ширина клиентской области окна в координатах канваса
//(в GUI-режиме равна ширине канваса, WM может изменить размер контента во время работы - ресайз курсором)
static int32_t skel_face_w(void)
{
    return ui.gui ? (int32_t)ui.canvas.w : (ui.win_w - 2 * SK_FACE_DX);
}

//Кнопка close заголовка (единственная, UGUI_BTN_CLOSE):
//Геометрия как в ugui (отступ 2px от рамки, справа, 14x14).
//Только прямой режим - под WM декор рисует chorus и его кнопки
static bool pt_in_closebtn(int16_t x, int16_t y)
{
    if (ui.gui) return false;
    return (x >= ui.win_x + ui.win_w - 2 - 14 &&
            x <  ui.win_x + ui.win_w - 2 &&
            y >= ui.win_y + 2 && y < ui.win_y + 2 + 14);
}

//Пересекается ли прямоугольник (x,y,w,h) с прямоугольником r
static bool rect_hit(const ugui_rect_t *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    return (x < r->x + r->w && r->x < x + w &&
            y < r->y + r->h && r->y < y + h);
}

//=== Логика приложения: Коллбеки элементов ===
//Обработчики меняют только состояние и заказывают перерисовку флагами dirty_*.

static void on_btn_greet(void)
{
    ui.click_count++;

    if (!ui.greet_on)
    {
        strcpy(ui.msg, "Приветствие выключено (чекбокс).");
        ui.msg_color = 0x00805818;
    }
    else if (ui.name[0] == '\0')
    {
        strcpy(ui.msg, "Сэнэбти, незнакомец!");
        ui.msg_color = 0x00245824;
    }
    else
    {
        strcpy(ui.msg, "Сэнэбти, ");
        int len = (int)strlen(ui.msg);
        for (int i = 0; ui.name[i] != '\0' && len < 70; i++) ui.msg[len++] = ui.name[i];
        ui.msg[len++] = '!';
        ui.msg[len] = '\0';
        ui.msg_color = 0x00245824;
    }
    ui.dirty_msg = 1;
}

static void on_btn_clear(void)
{
    ui.name[0] = '\0';
    ui.caret = 0;
    ui.msg[0] = '\0';
    ui.dirty_ed = 1;
    ui.dirty_msg = 1;
}

static void on_check_toggle(void)
{
    ui.greet_on = ui.greet_on ? 0 : 1;
    ui.dirty_check = 1;
}

//Кнопка close заголовка:
//Приложение завершается (в окружении WM ядро увидит смерть процесса и закроет окно).
//Запрос закрытия - через ui.tb_closed, главное цикл это увидит
static void on_close(void)
{
    ui.tb_closed = true;
}

//=== Геометрия ===

//Виджеты в координатах клиентской области окна (в GUI-режиме клиентская область = канвас контента,
//в прямом - окно 280x172 со смещением клиентской области SK_FACE_DX/DY).
//edit-поле тянется к правому краю, "Очистить" прижимается к нему -
//при ресайзе окна раскладка перестраивается под новый размер
static void skel_layout(void)
{
    int32_t bx = skel_bx();
    int32_t by = skel_by();
    int32_t fw = skel_face_w();

    ui.ed_name.x = bx + 84;
    ui.ed_name.y = by + 8;
    ui.ed_name.w = fw - 84 - 12;
    if (ui.ed_name.w < 32) ui.ed_name.w = 32;
    ui.ed_name.h = 18;

    ui.cb_greet.x = bx + 16;
    ui.cb_greet.y = by + 38;
    ui.cb_greet.w = 12;
    ui.cb_greet.h = 12;

    ui.btn_greet.x = bx + 16;
    ui.btn_greet.y = by + 66;
    ui.btn_greet.w = 122;
    ui.btn_greet.h = 22;

    ui.btn_clear.x = bx + fw - 16 - 96;
    if (ui.btn_clear.x < ui.btn_greet.x + ui.btn_greet.w + 8)
    {
        ui.btn_clear.x = ui.btn_greet.x + ui.btn_greet.w + 8;
    }
    ui.btn_clear.y = by + 66;
    ui.btn_clear.w = 96;
    ui.btn_clear.h = 22;
}

//=== Выкладка ===

//Выложить регион: Под WM - в GUI-слот (канал клиент -> WM), без WM - на экран
static void skel_blit(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (ui.gui)
    {
        utty_win_put(ui.win_id, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h,
                     ui.canvas.w * ui.canvas.cpp, ui.canvas.pix);
        return;
    }
    ugui_blit_region(&ui.canvas, x, y, w, h);
}

//Цвет фона канваса вокруг виджетов (для подложек частичной перерисовки):
//в GUI-режиме - клиентская область PANEL, в прямом - градиент рабочего стола
static uint32_t skel_bg_color(void)
{
    return ui.gui ? SK_FACE_BG : 0x00002940;
}

//=== Отрисовка ===

//Полная перерисовка канваса (курсор красит вызывающий код перед блитом - только прямой режим)
static void skel_render(void)
{
    ugui_canvas_t *c = &ui.canvas;
    const ugui_atlas_img_t *atlas = &ui.atlas;
    int32_t bx = skel_bx();

    if (ui.gui)
    {
        //Клиентская область chorus-окна: Фон + виджеты (декор рисует WM)
        ugui_fill_rect(c, 0, 0, (int32_t)c->w, (int32_t)c->h, SK_FACE_BG);
    }
    else
    {
        ugui_fill_gradient_v(c, 0x00001C30, 0x00003A55);
        ugui_window(c, atlas, ui.win_x, ui.win_y, ui.win_w, ui.win_h,
                    "Пример chorus-приложения", UGUI_BTN_CLOSE, 1, NULL);
    }

    ugui_label(c, bx + 16, ui.ed_name.y + 5, "Имя:", 0x00242830);
    ugui_edit(c, atlas, ui.ed_name.x, ui.ed_name.y, ui.ed_name.w, ui.ed_name.h,
              ui.name, ui.caret, ui.focus == FOCUS_EDIT, 0);

    ugui_checkbox(c, atlas, ui.cb_greet.x, ui.cb_greet.y, ui.greet_on ? 1 : 0);
    ugui_label(c, ui.cb_greet.x + 20, ui.cb_greet.y + 2,
               "Приветствовать по имени", 0x00242830);

    ugui_button(c, atlas, ui.btn_greet.x, ui.btn_greet.y,
                ui.btn_greet.w, ui.btn_greet.h, "Поздороваться", ui.btn_state[0]);
    ugui_button(c, atlas, ui.btn_clear.x, ui.btn_clear.y,
                ui.btn_clear.w, ui.btn_clear.h, "Очистить", ui.btn_state[1]);

    //Зона сообщений
    int32_t my = ui.btn_greet.y + ui.btn_greet.h + 10;
    if (ui.msg[0] != '\0')
    {
        ugui_label(c, bx + 16, my, ui.msg, ui.msg_color);
    }
    char cnt[48];
    strcpy(cnt, "Нажатий: ");
    uitoa((unsigned int)ui.click_count, cnt + strlen(cnt), 10);
    //на серой клиентской области PANEL цвет темный, на темном градиенте в прямом режиме светлый
    ugui_label(c, bx + 16, my + 14, cnt,
               ui.gui ? 0x002A3038 : 0x00C8D4E4);

    ui.dirty = 0;
    ui.dirty_ed = ui.dirty_check = ui.dirty_msg = 0;
    ui.dirty_btn[0] = ui.dirty_btn[1] = 0;
    if (!ui.gui) ugui_cursor_reset();   //фон под курсором протух (прямой режим)
}

//Частичная перерисовка: Только изменившиеся виджеты (+ курсор в прямом режиме)
static void skel_render_partial(int16_t mx, int16_t my)
{
    ugui_canvas_t *c = &ui.canvas;
    const ugui_atlas_img_t *atlas = &ui.atlas;

    //Блит-план: Виджеты + старый/новый прямоугольники курсора
    ugui_rect_t reg[6];
    int nr = 0;

    int32_t orx = 0, ory = 0, orw = 0, orh = 0;
    bool had_cursor = ui.gui ? false : ugui_cursor_current_rect(c, &orx, &ory, &orw, &orh);

    int32_t nrx = 0, nry = 0, nrw = 0, nrh = 0;
    if (ui.have_mouse && !ui.gui)
    {
        ugui_cursor_screen_rect(mx, my, UGUI_CURSOR_ARROW, &nrx, &nry, &nrw, &nrh, c);
    }

    //Курсор перекрашивается при сдвиге или пересечении с перерисовкой
    bool repaint_cursor = !ui.gui && had_cursor &&
        ((nrx != orx || nry != ory || nrw != orw || nrh != orh) ||
         (ui.dirty_ed      && rect_hit(&ui.ed_name,  orx, ory, orw, orh)) ||
         (ui.dirty_check   && rect_hit(&ui.cb_greet, orx, ory, orw, orh)) ||
         (ui.dirty_btn[0]  && rect_hit(&ui.btn_greet, orx, ory, orw, orh)) ||
         (ui.dirty_btn[1]  && rect_hit(&ui.btn_clear, orx, ory, orw, orh)) ||
         ui.dirty_msg);

    if (ui.dirty_ed)    reg[nr++] = ui.ed_name;
    if (ui.dirty_check) reg[nr++] = ui.cb_greet;
    if (ui.dirty_btn[0]) reg[nr++] = ui.btn_greet;
    if (ui.dirty_btn[1]) reg[nr++] = ui.btn_clear;
    if (ui.dirty_msg)
    {
        reg[nr].x = skel_bx() + 14;
        reg[nr].y = ui.btn_greet.y + ui.btn_greet.h + 6;
        reg[nr].w = skel_face_w() - 28;
        reg[nr].h = 30;
        nr++;
    }

    if (repaint_cursor)
    {
        ugui_cursor_erase(c);
        reg[nr].x = orx; reg[nr].y = ory; reg[nr].w = orw; reg[nr].h = orh;
        nr++;
    }

    //Перерисовать изменившиеся виджеты
    if (ui.dirty_ed)
    {
        //Подложка перезаливкой чуть шире поля
        ugui_fill_rect(c, ui.ed_name.x - 2, ui.ed_name.y - 2,
                       ui.ed_name.w + 4, ui.ed_name.h + 4, skel_bg_color());
        ugui_edit(c, atlas, ui.ed_name.x, ui.ed_name.y, ui.ed_name.w, ui.ed_name.h,
                  ui.name, ui.caret, ui.focus == FOCUS_EDIT, 0);
        ui.dirty_ed = 0;
    }
    if (ui.dirty_check)
    {
        ugui_fill_rect(c, ui.cb_greet.x - 2, ui.cb_greet.y - 2,
                       12 + 4, 12 + 4, skel_bg_color());
        ugui_checkbox(c, atlas, ui.cb_greet.x, ui.cb_greet.y, ui.greet_on ? 1 : 0);
        ui.dirty_check = 0;
    }
    if (ui.dirty_btn[0])
    {
        ugui_button(c, atlas, ui.btn_greet.x, ui.btn_greet.y,
                    ui.btn_greet.w, ui.btn_greet.h, "Поздороваться", ui.btn_state[0]);
        ui.dirty_btn[0] = 0;
    }
    if (ui.dirty_btn[1])
    {
        ugui_button(c, atlas, ui.btn_clear.x, ui.btn_clear.y,
                    ui.btn_clear.w, ui.btn_clear.h, "Очистить", ui.btn_state[1]);
        ui.dirty_btn[1] = 0;
    }
    if (ui.dirty_msg)
    {
        int32_t mx2 = skel_bx() + 16;
        int32_t my2 = ui.btn_greet.y + ui.btn_greet.h + 10;
        ugui_fill_rect(c, mx2 - 2, my2 - 2, skel_face_w() - 28, 30, skel_bg_color());
        if (ui.msg[0] != '\0')
        {
            ugui_label(c, mx2, my2, ui.msg, ui.msg_color);
        }
        char cnt[48];
        strcpy(cnt, "Нажатий: ");
        uitoa((unsigned int)ui.click_count, cnt + strlen(cnt), 10);
        ugui_label(c, mx2, my2 + 14, cnt,
                   ui.gui ? 0x002A3038 : 0x00C8D4E4);
        ui.dirty_msg = 0;
    }

    //Курсор в новом месте (запомнит свежий фон)
    if (repaint_cursor)
    {
        ugui_cursor_paint(c, &ui.cursors, UGUI_CURSOR_ARROW, mx, my);
        if (nrx != orx || nry != ory || nrw != orw || nrh != orh)
        {
            reg[nr].x = nrx; reg[nr].y = nry; reg[nr].w = nrw; reg[nr].h = nrh;
            nr++;
        }
    }

    for (int i = 0; i < nr; i++)
    {
        skel_blit(reg[i].x, reg[i].y, reg[i].w, reg[i].h);
    }
}

//=== Фокус ===

static void skel_focus_next(void)
{
    ui.focus = (ui.focus + 1) % FOCUS_COUNT;
    ui.dirty_ed = 1;
    ui.dirty_check = 1;
    ui.dirty_btn[0] = 1;
    ui.dirty_btn[1] = 1;
}

static void skel_focus_activate(void)
{
    switch (ui.focus)
    {
    case FOCUS_CHECK:  on_check_toggle(); break;
    case FOCUS_GREET:  on_btn_greet();    break;
    case FOCUS_CLEAR:  on_btn_clear();    break;
    default: skel_focus_next(); break;    //edit: TAB дальше
    }
}

//=== Ввод: клавиатура (raw сканкоды + keymap) ===

static bool kbd_shift = false;

//true - приложение должно завершиться
static bool skel_key(uint32_t sc, uint32_t type, locale_keymap_t *km)
{
    if (sc == 0x2A || sc == 0x36)         //Shift
    {
        kbd_shift = (type == 1);
        return false;
    }
    if (type != 1) return false;
    if (sc >= 128) return false;

    if (sc == 0x0F)                       //TAB
    {
        skel_focus_next();
        return false;
    }
    if (sc == 0x1C)                       //Enter
    {
        skel_focus_activate();
        return false;
    }
    if (sc == 0x0E && ui.focus == FOCUS_EDIT)   //Backspace
    {
        if (ugui_edit_backspace(ui.name, &ui.caret) == 0) ui.dirty_ed = 1;
        return false;
    }
    if (sc == 0x39 && ui.focus == FOCUS_CHECK)  //Space на чекбоксе
    {
        on_check_toggle();
        return false;
    }

    uint32_t cp = kbd_shift ? km->shift[sc] : km->normal[sc];
    if (ui.focus == FOCUS_EDIT && cp >= 0x20 && cp < 0x10000)
    {
        if (ui.caret < MAX_GLYPHS &&
                ugui_edit_insert(ui.name, MAX_NAME, &ui.caret, cp) == 0)
        {
            ui.dirty_ed = 1;
        }
    }
    return false;
}

//=== Ввод: Мышь ===

static void skel_mouse_press(int16_t mx, int16_t my)
{
    //Кнопка close заголовка: Захват (нажать = закрыть при отпускании на ней)
    if (pt_in_closebtn(mx, my))
    {
        ui.tb_pressed = true;
        return;
    }

    int new_focus = ui.focus;

    if (pt_in(&ui.ed_name, mx, my))        new_focus = FOCUS_EDIT;
    else if (pt_in(&ui.cb_greet, mx, my))  { new_focus = FOCUS_CHECK; on_check_toggle(); }
    else if (pt_in(&ui.btn_greet, mx, my)) new_focus = FOCUS_GREET;
    else if (pt_in(&ui.btn_clear, mx, my)) new_focus = FOCUS_CLEAR;

    if (new_focus != ui.focus)
    {
        ui.focus = new_focus;
        ui.dirty_ed = 1;
        ui.dirty_check = 1;
        ui.btn_state[0] = UGUI_STATE_NORMAL;
        ui.btn_state[1] = UGUI_STATE_NORMAL;
        ui.dirty_btn[0] = 1;
        ui.dirty_btn[1] = 1;
    }
}

//true - отпущена кнопка "Поздороваться" внутри себя (нажать)
static bool skel_mouse_release(int16_t mx, int16_t my)
{
    if (ui.tb_pressed)
    {
        ui.tb_pressed = false;
        if (pt_in_closebtn(mx, my))
        {
            on_close();
            return false;   //завершение - по флагу tb_closed из main
        }
        return false;
    }

    if (ui.btn_state[0] == UGUI_STATE_PRESS && pt_in(&ui.btn_greet, mx, my)) return true;
    if (ui.btn_state[1] == UGUI_STATE_PRESS && pt_in(&ui.btn_clear, mx, my))
    {
        on_btn_clear();
    }
    return false;
}

//Состояния кнопок (наведение/захват)
static void skel_btn_states(int16_t mx, int16_t my, int left_pressed)
{
    for (int b = 0; b < 2; b++)
    {
        const ugui_rect_t *r = (b == 0) ? &ui.btn_greet : &ui.btn_clear;
        int kb_focus = (ui.focus == FOCUS_GREET + b);
        int st;
        if (left_pressed && pt_in(r, mx, my) && kb_focus) st = UGUI_STATE_PRESS;
        else if (pt_in(r, mx, my) || kb_focus)            st = UGUI_STATE_HOVER;
        else                                              st = UGUI_STATE_NORMAL;
        if (st != ui.btn_state[b])
        {
            ui.btn_state[b] = st;
            ui.dirty_btn[b] = 1;
        }
    }
}

//=== События окна (GUI-режим) ===

//Разобрать события окна из кольца GUI-слота (кладет их WM):
//Мышь в координатах контента + фокус
static void skel_pump_events(void)
{
    uint32_t evs[32];
    int n = utty_win_get_events(ui.win_id, evs, 32);
    if (n <= 0) return;

    for (int i = 0; i < n; i++)
    {
        uint32_t ev = evs[i];

        if (utty_win_ev_type(ev) == WM_GUI_EV_TYPE_MOUSE)
        {
            ui.have_mouse = true;
            ui.mouse_x = (int16_t)utty_win_ev_x(ev);
            ui.mouse_y = (int16_t)utty_win_ev_y(ev);

            uint32_t buttons = utty_win_ev_buttons(ev);
            if (buttons & U_MOUSE_BTN_LEFT)
            {
                if (!(ui.last_buttons & U_MOUSE_BTN_LEFT))
                {
                    skel_mouse_press(ui.mouse_x, ui.mouse_y);
                }
            }
            else if (ui.last_buttons & U_MOUSE_BTN_LEFT)
            {
                if (skel_mouse_release(ui.mouse_x, ui.mouse_y)) on_btn_greet();
            }
            ui.last_buttons = (uint8_t)buttons;
        }
        else if (utty_win_ev_type(ev) == WM_GUI_EV_TYPE_FOCUS)
        {
            //Фокус окна (пока только состояние, виджетам не нужно)
        }
    }
}

//=== main ===

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    //Режим экрана: Под зарегистрированным WM - GUI-окно через канал
    //"клиент -> WM" (декор рисует chorus, приложение - клиентская область окна).
    //без WM - весь экран напрямую
    ui.gui = utty_wm_active() ? 1 : 0;

    uint32_t pitch = 0, bpp = 0;
    get_fb_info(&pitch, &bpp, &ui.scr_w, &ui.scr_h);
    if (ui.scr_w == 0 || ui.scr_h == 0)
    {
        ui.scr_w = 1024;
        ui.scr_h = 768;
    }
    if (bpp != 16 && bpp != 24 && bpp != 32)
    {
        printf("skelapp: Нужен графический режим 16/24/32bpp (сейчас %u)\n", (unsigned)bpp);
        return 1;
    }

    //Атласы из /config/wm/config.cfg
    char atlas_path[128];
    char cursors_path[128];
    cfg_file_t *cfg = cfg_open(WM_CFG_PATH, FS_OPEN_READ, true);
    if (cfg)
    {
        cfg_read_string(cfg, "wm", "atlas",   ATLAS_DEFAULT,   atlas_path, sizeof(atlas_path));
        cfg_read_string(cfg, "wm", "cursors", CURSORS_DEFAULT, cursors_path, sizeof(cursors_path));
        cfg_close(cfg);
    }
    else
    {
        strcpy(atlas_path, ATLAS_DEFAULT);
        strcpy(cursors_path, CURSORS_DEFAULT);
    }

    if (ugui_atlas_load(atlas_path, &ui.atlas) != 0)
    {
        printf("skelapp: Не удалось загрузить атлас %s\n", atlas_path);
        return 1;
    }
    //Курсоры нужны только в прямом режиме - под WM курсор рисует chorus
    if (!ui.gui && ugui_cursors_load(cursors_path, &ui.cursors) != 0)
    {
        printf("skelapp: Не удалось загрузить атлас курсоров %s\n", cursors_path);
        return 1;
    }

    //Состояние
    memset(ui.name, 0, sizeof(ui.name));
    ui.caret = 0;
    ui.greet_on = 1;
    ui.focus = FOCUS_EDIT;
    ui.btn_state[0] = ui.btn_state[1] = UGUI_STATE_NORMAL;
    ui.msg[0] = '\0';
    ui.msg_color = 0x00245824;
    ui.click_count = 0;
    ui.dirty = 1;
    ui.have_mouse = false;
    ui.mouse_x = 0;
    ui.mouse_y = 0;
    ui.last_buttons = 0;
    ui.tb_pressed = false;
    ui.tb_closed = false;

    if (ui.gui)
    {
        //GUI-окно: Контент - клиентская область окна (декор рисует chorus).
        //cpp возвращает ядро - нативный формат экрана, канвас обязан ему соответствовать
        uint32_t cpp = 0;
        if (utty_win_open(SK_GUI_W, SK_GUI_H, "skelapp", &ui.win_id, &cpp) != WM_OK)
        {
            printf("skelapp: Не удалось открыть GUI-окно (WM_OP_WIN_OPEN).\n");
            ugui_atlas_free(&ui.atlas);
            return 1;
        }
        if (ugui_canvas_init(&ui.canvas, SK_GUI_W, SK_GUI_H,
                             cpp ? cpp : (uint32_t)(bpp / 8)) != 0)
        {
            printf("skelapp: Не хватило памяти под канвас %ux%u\n",
                   (unsigned)SK_GUI_W, (unsigned)SK_GUI_H);
            utty_win_close(ui.win_id);
            ugui_atlas_free(&ui.atlas);
            return 1;
        }
    }
    else
    {
        if (ugui_canvas_init(&ui.canvas, ui.scr_w, ui.scr_h, bpp / 8) != 0)
        {
            printf("skelapp: Не хватило памяти под канвас %ux%u\n",
                   (unsigned)ui.scr_w, (unsigned)ui.scr_h);
            ugui_atlas_free(&ui.atlas);
            return 1;
        }

        //Окно 280x172 по центру экрана (канвас - весь экран)
        ui.win_w = 280;
        ui.win_h = 172;
        ui.win_x = (int32_t)((ui.scr_w - ui.win_w) / 2);
        ui.win_y = (int32_t)((ui.scr_h - ui.win_h) / 2);
        if (ui.win_x < 0) ui.win_x = 0;
        if (ui.win_y < 0) ui.win_y = 0;
    }
    skel_layout();

    strcpy(ui.msg, "Заполните имя и нажмите кнопку.");
    ui.msg_color = 0x00245824;

    //Клавиатура в raw: Сканкоды читаем сами (в GUI-режиме фокус окна chorus
    //доставляет их в tty клиента - сюда)
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);

    if (!ui.gui)
    {
        u_mouse_set_pos((int16_t)(ui.scr_w / 2), (int16_t)(ui.scr_h / 2));
    }

    //--- Главный цикл ---
    locale_keymap_t km;
    memset(&km, 0, sizeof(km));

    uint32_t last_blink = 0;
    bool done = false;

    while (!done)
    {
        //0) GUI-режим: Синхронизация с размером слота и состояние слота (закрылся - выход)
        if (ui.gui)
        {
            wm_win_info_arg_t wi;
            if (utty_win_query(ui.win_id, 0, &wi) != WM_OK || !wi.state)
            {
                done = true;   //Слот закрылся (WM умер/убрал окно)
            }
            else if (wi.w != ui.canvas.w || wi.h != ui.canvas.h)
            {
                //Новый размер: Канвас перевыделяется, раскладка и полный кадр заново
                ugui_canvas_t nc;
                if (ugui_canvas_init(&nc, wi.w, wi.h, ui.canvas.cpp) == 0)
                {
                    ugui_canvas_free(&ui.canvas);
                    ui.canvas = nc;
                    skel_layout();
                    ui.dirty = 1;
                }
                else
                {
                    ugui_canvas_free(&nc);   //Не хватило памяти - оставляем как было
                }
            }
        }

        //1) Клавиатура
        while (u_kbhit())
        {
            uint32_t ev = u_read_scancode();
            if (ev == 0) break;
            if (skel_key(ev & 0xFF, (ev >> 8) & 0xFF, &km)) done = true;
        }

        //2) Мышь: В GUI-режиме - события окна от WM, в прямом - опрос ядра
        if (ui.gui)
        {
            skel_pump_events();
        }
        else
        {
            u_mouse_state_t ms;
            if (u_mouse_poll(&ms) == 0)
            {
                ui.have_mouse = true;
                ui.mouse_x = ms.x;
                ui.mouse_y = ms.y;

                if (ms.buttons & U_MOUSE_BTN_LEFT)
                {
                    if (!(ui.last_buttons & U_MOUSE_BTN_LEFT))
                    {
                        skel_mouse_press(ui.mouse_x, ui.mouse_y);
                    }
                }
                else if (ui.last_buttons & U_MOUSE_BTN_LEFT)
                {
                    if (skel_mouse_release(ui.mouse_x, ui.mouse_y)) on_btn_greet();
                }
                ui.last_buttons = ms.buttons;
            }
        }

        //3) Кнопка close заголовка (прямой режим): Нажали и отпустили на ней
        if (ui.tb_closed)
        {
            done = true;
        }

        //4) Состояния кнопок
        skel_btn_states(ui.mouse_x, ui.mouse_y,
                        (ui.last_buttons & U_MOUSE_BTN_LEFT) ? 1 : 0);

        //5) Мигание каретки: Раз в 20 тиков
        uint32_t blink = (get_ticks() / 20) & 1u;
        if (blink != last_blink)
        {
            last_blink = blink;
            if (ui.focus == FOCUS_EDIT) ui.dirty_ed = 1;
        }

        //6) Отрисовка: Полный кадр по dirty, иначе частичные регионы
        if (ui.dirty)
        {
            skel_render();
            if (!ui.gui && ui.have_mouse)
            {
                ugui_cursor_paint(&ui.canvas, &ui.cursors, UGUI_CURSOR_ARROW,
                                  ui.mouse_x, ui.mouse_y);
            }
            skel_blit(0, 0, (int32_t)ui.canvas.w, (int32_t)ui.canvas.h);
        }
        else
        {
            skel_render_partial(ui.mouse_x, ui.mouse_y);
        }

        //7) Раскладка перечитывается каждый кадр (Ctrl+Shift в ядре)
        if (u_locale_get_keymap(&km) != 0) memset(&km, 0, sizeof(km));

        yield();
    }

    //Закрыть GUI-слот (chorus увидит и уберет окно, при смерти процесса
    //слот закрывается и сам)
    if (ui.gui) utty_win_close(ui.win_id);

    ugui_canvas_free(&ui.canvas);
    ugui_atlas_free(&ui.atlas);
    ugui_atlas_free(&ui.cursors);
    return 0;
}
