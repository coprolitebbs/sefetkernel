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
//- собственный канвас (ugui_canvas_t) и атласы из /config/wm/config.cfg;
//- декор окна рисует сам клиент (ugui_window: Титлбар, кнопка close);
//- элементы: Подписи, edit-поле, checkbox, кнопки;
//- привязка функций к элементам: Коллбеки on_btn_greet/on_btn_clear/
//  on_check_toggle/on_close, вызываемые из цикла событий;
//- фокус по клику и TAB, ввод текста (raw-сканкоды + SYS_LOCALE_GET_KEYMAP),
//- частичная перерисовка (полный кадр - при старте и по dirty-флагам).

//Модель работы с экраном (этап 1): Пока у chorus нет канала канвасов
//"клиент -> WM" (отдельная работа - общая память клиент/WM), приложение
//рисует окно в собственный канвас на весь экран и выкладывает его через
//SYS_FB_BLIT, как glogin. Все обращения к экрану сосредоточены в
//skel_render()/skel_render_partial() - при появлении канала у chorus меняются только они,
//логика (виджеты/коллбеки) переносится как есть.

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
    //Кнопка close титлбара: нажатие/отпускание/запрос закрытия
    bool     tb_pressed;
    bool     tb_closed;
} skel_ui_t;

static skel_ui_t ui;

//=== Помощники ===

static bool pt_in(const ugui_rect_t *r, int16_t x, int16_t y)
{
    return (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h);
}

//Кнопка close титлбара (единственная, UGUI_BTN_CLOSE): геометрия как в ugui
//(отступ 2px от рамки, справа, 14x14)
static bool pt_in_closebtn(int16_t x, int16_t y)
{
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

//Кнопка close титлбара: Приложение завершается
//(в окружении WM ядро увидит смерть процесса и закроет окно).
//Запрос закрытия - через ui.tb_closed, главное цикл это увидит
static void on_close(void)
{
    ui.tb_closed = true;
}

//=== Геометрия ===

static void skel_layout(void)
{
    int32_t wx = ui.win_x, wy = ui.win_y;
    ui.ed_name.x = wx + 88;
    ui.ed_name.y = wy + 30;
    ui.ed_name.w = 160;
    ui.ed_name.h = 18;

    ui.cb_greet.x = wx + 20;
    ui.cb_greet.y = wy + 60;
    ui.cb_greet.w = 12;
    ui.cb_greet.h = 12;

    ui.btn_greet.x = wx + 20;
    ui.btn_greet.y = wy + 88;
    ui.btn_greet.w = 122;
    ui.btn_greet.h = 22;

    ui.btn_clear.x = wx + 154;
    ui.btn_clear.y = wy + 88;
    ui.btn_clear.w = 96;
    ui.btn_clear.h = 22;
}

//=== Отрисовка ===

//Полная перерисовка канваса (курсор красит вызывающий код перед блитом)
static void skel_render(void)
{
    ugui_canvas_t *c = &ui.canvas;
    const ugui_atlas_img_t *atlas = &ui.atlas;

    ugui_fill_gradient_v(c, 0x00001C30, 0x00003A55);

    ugui_window(c, atlas, ui.win_x, ui.win_y, ui.win_w, ui.win_h,
                "Пример chorus-приложения", UGUI_BTN_CLOSE, 1, NULL);

    ugui_label(c, ui.win_x + 20, ui.ed_name.y + 5, "Имя:", 0x00242830);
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
        ugui_label(c, ui.win_x + 20, my, ui.msg, ui.msg_color);
    }
    char cnt[48];
    strcpy(cnt, "Нажатий: ");
    uitoa((unsigned int)ui.click_count, cnt + strlen(cnt), 10);
    ugui_label(c, ui.win_x + 20, my + 14, cnt, 0x00C8D4E4);

    ui.dirty = 0;
    ui.dirty_ed = ui.dirty_check = ui.dirty_msg = 0;
    ui.dirty_btn[0] = ui.dirty_btn[1] = 0;
    ugui_cursor_reset();   //фон под курсором протух
}

//Частичная перерисовка: Только изменившиеся виджеты (+ курсор)
static void skel_render_partial(int16_t mx, int16_t my)
{
    ugui_canvas_t *c = &ui.canvas;
    const ugui_atlas_img_t *atlas = &ui.atlas;

    //Блит-план: Виджеты + старый/новый прямоугольники курсора
    ugui_rect_t reg[6];
    int nr = 0;

    int32_t orx = 0, ory = 0, orw = 0, orh = 0;
    bool had_cursor = ugui_cursor_current_rect(c, &orx, &ory, &orw, &orh);

    int32_t nrx = 0, nry = 0, nrw = 0, nrh = 0;
    if (ui.have_mouse)
    {
        ugui_cursor_screen_rect(mx, my, UGUI_CURSOR_ARROW, &nrx, &nry, &nrw, &nrh, c);
    }

    //Курсор перекрашивается при сдвиге или пересечении с перерисовкой
    bool repaint_cursor = had_cursor &&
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
        reg[nr].x = ui.win_x + 18;
        reg[nr].y = ui.btn_greet.y + ui.btn_greet.h + 6;
        reg[nr].w = ui.win_w - 36;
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
        //Фон зоны edit - градиент: Подложка перезаливкой чуть шире поля
        ugui_fill_rect(c, ui.ed_name.x - 2, ui.ed_name.y - 2,
                       ui.ed_name.w + 4, ui.ed_name.h + 4, 0x00002940);
        ugui_edit(c, atlas, ui.ed_name.x, ui.ed_name.y, ui.ed_name.w, ui.ed_name.h,
                  ui.name, ui.caret, ui.focus == FOCUS_EDIT, 0);
        ui.dirty_ed = 0;
    }
    if (ui.dirty_check)
    {
        ugui_fill_rect(c, ui.cb_greet.x - 2, ui.cb_greet.y - 2,
                       12 + 4, 12 + 4, 0x00002940);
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
        int32_t mx2 = ui.win_x + 20;
        int32_t my2 = ui.btn_greet.y + ui.btn_greet.h + 10;
        ugui_fill_rect(c, mx2 - 2, my2 - 2, ui.win_w - 36, 30, 0x00002940);
        if (ui.msg[0] != '\0')
        {
            ugui_label(c, mx2, my2, ui.msg, ui.msg_color);
        }
        char cnt[48];
        strcpy(cnt, "Нажатий: ");
        uitoa((unsigned int)ui.click_count, cnt + strlen(cnt), 10);
        ugui_label(c, mx2, my2 + 14, cnt, 0x00C8D4E4);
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
        ugui_blit_region(c, reg[i].x, reg[i].y, reg[i].w, reg[i].h);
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

//=== Ввод: мышь ===

static void skel_mouse_press(int16_t mx, int16_t my)
{
    //Кнопка close титлбара: захват (нажать = закрыть при отпускании на ней)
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

//=== main ===

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    //Экран захвачен оконным менеджером? Под WM ядро запрещает прямой вывод
    //в framebuffer (экран принадлежит chorus) - рисовать некуда. skelapp
    //объясняет это в своем окне-терминале и ждет клавишу, экран не трогает
    if (utty_wm_active())
    {
        u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);
        printf("skelapp: Экран занят оконным менеджером (chorus).\n"
               "\n"
               "Нажмите любую клавишу, чтобы закрыть это окно...");
        while (!u_kbhit()) yield();
        while (u_kbhit() && u_read_scancode() != 0) {}
        return 0;
    }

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
    if (ugui_cursors_load(cursors_path, &ui.cursors) != 0)
    {
        printf("skelapp: Не удалось загрузить атлас курсоров %s\n", cursors_path);
        return 1;
    }

    if (ugui_canvas_init(&ui.canvas, ui.scr_w, ui.scr_h, bpp / 8) != 0)
    {
        printf("skelapp: Не хватило памяти под канвас %ux%u\n",
               (unsigned)ui.scr_w, (unsigned)ui.scr_h);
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
    ui.tb_pressed = false;
    ui.tb_closed = false;

    ui.win_w = 280;
    ui.win_h = 172;
    ui.win_x = (int32_t)((ui.scr_w - ui.win_w) / 2);
    ui.win_y = (int32_t)((ui.scr_h - ui.win_h) / 2);
    if (ui.win_x < 0) ui.win_x = 0;
    if (ui.win_y < 0) ui.win_y = 0;
    skel_layout();

    strcpy(ui.msg, "Заполните имя и нажмите кнопку.");
    ui.msg_color = 0x00245824;

    //Клавиатура в raw: Сканкоды читаем сами
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);

    u_mouse_set_pos((int16_t)(ui.scr_w / 2), (int16_t)(ui.scr_h / 2));

    //--- Главный цикл ---
    locale_keymap_t km;
    memset(&km, 0, sizeof(km));

    int16_t  mouse_x = 0, mouse_y = 0;
    uint8_t  last_buttons = 0;
    uint32_t last_blink = 0;

    bool done = false;

    while (!done)
    {
        //1) Клавиатура
        while (u_kbhit())
        {
            uint32_t ev = u_read_scancode();
            if (ev == 0) break;
            if (skel_key(ev & 0xFF, (ev >> 8) & 0xFF, &km)) done = true;
        }

        //2) Мышь
        u_mouse_state_t ms;
        if (u_mouse_poll(&ms) == 0)
        {
            ui.have_mouse = true;
            mouse_x = ms.x;
            mouse_y = ms.y;

            if (ms.buttons & U_MOUSE_BTN_LEFT)
            {
                if (!(last_buttons & U_MOUSE_BTN_LEFT)) skel_mouse_press(mouse_x, mouse_y);
            }
            else if (last_buttons & U_MOUSE_BTN_LEFT)
            {
                if (skel_mouse_release(mouse_x, mouse_y)) on_btn_greet();
            }
            last_buttons = ms.buttons;
        }

        //3) Кнопка close титлбара: Нажали и отпустили на ней (коллбек on_close() выставил флаг tb_closed)
        if (ui.tb_closed)
        {
            done = true;
        }

        //4) Состояния кнопок
        skel_btn_states(mouse_x, mouse_y, (last_buttons & U_MOUSE_BTN_LEFT) ? 1 : 0);

        //5) Мигание каретки: Раз в 20 тиков
        uint32_t blink = (get_ticks() / 20) & 1u;
        if (blink != last_blink)
        {
            last_blink = blink;
            if (ui.focus == FOCUS_EDIT) ui.dirty_ed = 1;
        }

        //6) Отрисовка: полный кадр по dirty, иначе частичные регионы
        if (ui.dirty)
        {
            skel_render();
            if (ui.have_mouse)
            {
                ugui_cursor_paint(&ui.canvas, &ui.cursors, UGUI_CURSOR_ARROW,
                                  mouse_x, mouse_y);
            }
            ugui_blit_region(&ui.canvas, 0, 0, (int32_t)ui.scr_w, (int32_t)ui.scr_h);
        }
        else
        {
            skel_render_partial(mouse_x, mouse_y);
        }

        //7) Раскладка перечитывается каждый кадр (Ctrl+Shift в ядре)
        if (u_locale_get_keymap(&km) != 0) memset(&km, 0, sizeof(km));

        yield();
    }

    ugui_canvas_free(&ui.canvas);
    ugui_atlas_free(&ui.atlas);
    ugui_atlas_free(&ui.cursors);
    return 0;
}
