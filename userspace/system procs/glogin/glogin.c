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

//glogin — графический вариант login (Ring 3).
//
//Запускается ядром из boot.cfg ({main} login=/bin/glogin.elf) вместо
//консольного login.elf, до shell и автозагрузки:
//Пока SYS_LOGIN не вызван, kernel_init_thread не стартует userspace.
//Поведение при успехе то же, что у обычного login
//users.cfg + ksha256 + группа superuser + SYS_LOGIN + выход.

//- 3 попытки, при исчерпании - выход как у login.

#include "../../include/ustd.h"
#include "../../include/uconfig.h"
#include "../../include/fileattrs.h"
#include "../../include/uimage.h"      //get_fb_info
#include "../../include/ugui.h"
#include "../../include/mouse.h"
#include "../../include/syscall.h"     //TTY_KBD_RAW
#include "../../../include-kernel/lib.h"
#include "../../../include-kernel/ksha256.h"
//Палитра загрузочного экрана (фоновый градиент, SGI-оранжевый ошибок)
#include "../../../include-kernel/kload_screen.h"

//--- Конфиг WM (пути атласов) ---

#define WM_CFG_PATH        "/config/wm/config.cfg"
#define ATLAS_DEFAULT      "/config/wm/img/wmatlas.png"
#define CURSORS_DEFAULT    "/config/wm/img/wmcursors.png"

//--- Аутентификация (копия схемы login.c) ---

#define USERS_CFG_PATH   "/config/boot/users.cfg"
#define GROUPS_CFG_PATH  "/config/boot/groups.cfg"

#define MAX_INPUT        48       //лимит на имя/пароль (байт UTF-8)
#define MAX_GLYPHS       24       //лимит в глифах (в поле 192px видно 24)
#define SALT_HEX_LEN     16       //8 байт соли
#define SUPERUSER_GROUP  "superuser"
#define MAX_ATTEMPTS     3

//Проверка пары имя/пароль по users.cfg (salt_hex || pass -> SHA-256).
//При успехе возвращает true и заполняет креды
static bool check_user(const char *name, const char *pass,
                       uint32_t *out_uid, uint32_t *out_gid)
{
    cfg_file_t *cfg = cfg_open(USERS_CFG_PATH, FS_OPEN_READ, true);
    if (!cfg) return false;

    char section[80];
    //Секция пользователя: {user:имя}
    int pos = 0;
    const char *prefix = "user:";
    for (int i = 0; prefix[i] && pos < 70; i++) section[pos++] = prefix[i];
    for (int i = 0; name[i] && pos < 76; i++)   section[pos++] = name[i];
    section[pos] = '\0';

    char salt_hex[SALT_HEX_LEN + 1];
    char hash_hex[KSHA256_HEX_SIZE];

    int uid_val = cfg_read_int(cfg, section, "uid", -1);
    int gid_val = cfg_read_int(cfg, section, "gid", -1);
    int got_salt = cfg_read_string(cfg, section, "salt", "", salt_hex, sizeof(salt_hex));
    int got_hash = cfg_read_string(cfg, section, "hash", "", hash_hex, sizeof(hash_hex));
    cfg_close(cfg);

    if (uid_val < 0 || gid_val < 0 || !got_salt || !got_hash ||
        (int)strlen(salt_hex) != SALT_HEX_LEN ||
        (int)strlen(hash_hex) != KSHA256_DIGEST_SIZE * 2)
    {
        return false;
    }

    if (!ksha256_password_verify(salt_hex, pass, hash_hex)) return false;

    *out_uid = (uint32_t)uid_val;
    *out_gid = (uint32_t)gid_val;
    return true;
}

//Членство в группе superuser из /config/boot/groups.cfg
static bool is_superuser_member(const char *name)
{
    cfg_file_t *cfg = cfg_open(GROUPS_CFG_PATH, FS_OPEN_READ, true);
    if (!cfg) return false;

    char members[256];
    int got = cfg_read_string(cfg, "group:" SUPERUSER_GROUP, "members", "", members, sizeof(members));
    cfg_close(cfg);
    if (!got) return false;

    int name_len = (int)strlen(name);
    int i = 0;
    while (members[i] != '\0')
    {
        while (members[i] == ' ' || members[i] == ',') i++;
        if (members[i] == '\0') break;

        int start = i;
        while (members[i] != '\0' && members[i] != ',') i++;
        int end = i;
        while (end > start && members[end - 1] == ' ') end--;

        if (end - start == name_len)
        {
            bool eq = true;
            for (int k = 0; k < name_len; k++)
            {
                if (members[start + k] != name[k]) { eq = false; break; }
            }
            if (eq) return true;
        }
    }
    return false;
}

//--- Состояние интерфейса ---

//Фокус: 0 = edit логина, 1 = edit пароля, 2 = кнопка «Войти»
#define FOCUS_LOGIN  0
#define FOCUS_PASS   1
#define FOCUS_OKBTN  2

typedef struct
{
    ugui_canvas_t    canvas;
    ugui_atlas_img_t atlas;
    ugui_atlas_img_t cursors;
    uint32_t scr_w, scr_h;
    int32_t  win_x, win_y, win_w, win_h;      //окно входа
    ugui_rect_t ed_login, ed_pass, btn_ok;    //геометрия виджетов (абсолютные)
    char     name[MAX_INPUT];
    char     pass[MAX_INPUT];
    uint32_t caret_login, caret_pass;         //каретка в глифах
    int      focus;
    int      btn_state;                       //UGUI_STATE_* кнопки «Войти»
    char     msg[64];                         //строка под кнопкой (ошибка/приветствие)
    uint32_t msg_color;
    int      attempts_left;
    bool     dirty;                           //полная перерисовка канваса (редко)
    bool     dirty_ed[2];                     //частичная: перерисовать edit-поле (мигание/ввод/фокус)
    bool     dirty_btn;                       //частичная: перерисовать кнопку "Войти"
    bool     have_mouse;                      //мышь уже отдавала координаты
} glogin_ui_t;

static glogin_ui_t ui;

//Геометрия виджетов (под размер окна)
static void glogin_layout(void)
{
    int32_t wx = ui.win_x, wy = ui.win_y;
    ui.ed_login.x = wx + 76;
    ui.ed_login.y = wy + 30;
    ui.ed_login.w = 188;
    ui.ed_login.h = 18;

    ui.ed_pass.x = wx + 76;
    ui.ed_pass.y = wy + 58;
    ui.ed_pass.w = 188;
    ui.ed_pass.h = 18;

    ui.btn_ok.x = wx + (ui.win_w - 100) / 2;
    ui.btn_ok.y = wy + 90;
    ui.btn_ok.w = 100;
    ui.btn_ok.h = 22;
}

static void glogin_set_msg(const char *text, uint32_t color)
{
    int len = 0;
    while (text[len] != '\0' && len < 62) { ui.msg[len] = text[len]; len++; }
    ui.msg[len] = '\0';
    ui.msg_color = color;
    ui.dirty = 1;
}

//Полная перерисовка канваса (без курсора: в полном кадре курсор красит
//в канвас вызывающий код - прямо перед блитом, см. главный цикл)
static void glogin_render(void)
{
    ugui_canvas_t *c = &ui.canvas;
    const ugui_atlas_img_t *atlas = &ui.atlas;

    //Градиент из палитры загрузочного экрана (kload_screen.h)
    ugui_fill_gradient_v(c, C_BG_TOP, C_BG_BOTTOM);

    //Окно входа: Титлбар без кнопок окна (закрывать нечего)
    ugui_window(c, atlas, ui.win_x, ui.win_y, ui.win_w, ui.win_h,
                "Сефет ОС - вход", 0, 1, NULL);

    //Подписи и поля
    ugui_label(c, ui.win_x + 14, ui.ed_login.y + 5, "Логин:", 0x00242830);
    ugui_edit(c, atlas, ui.ed_login.x, ui.ed_login.y, ui.ed_login.w, ui.ed_login.h,
              ui.name, ui.caret_login, ui.focus == FOCUS_LOGIN, 0);
    ugui_label(c, ui.win_x + 14, ui.ed_pass.y + 5, "Пароль:", 0x00242830);
    ugui_edit(c, atlas, ui.ed_pass.x, ui.ed_pass.y, ui.ed_pass.w, ui.ed_pass.h,
              ui.pass, ui.caret_pass, ui.focus == FOCUS_PASS, 1);

    //Кнопка "Войти"
    ugui_button(c, atlas, ui.btn_ok.x, ui.btn_ok.y, ui.btn_ok.w, ui.btn_ok.h,
                "Войти", ui.btn_state);

    //Строка сообщения (ошибка - SGI-оранжевый из kload_screen.h)
    if (ui.msg[0] != '\0')
    {
        int32_t tw = ugui_text_width(ui.msg);
        int32_t mx = ui.win_x + (ui.win_w - tw) / 2;
        if (mx < ui.win_x + 6) mx = ui.win_x + 6;
        ugui_label(c, mx, ui.btn_ok.y + ui.btn_ok.h + 8, ui.msg, ui.msg_color);
    }

    ui.dirty = 0;
    ui.dirty_ed[0] = ui.dirty_ed[1] = 0;
    ui.dirty_btn = 0;
    ugui_cursor_reset();   //Фон под курсором протух - при следующем кадре перерисуется
}

//Пересекается ли прямоугольник (x,y,w,h) с прямоугольником r
static bool rect_hit(const ugui_rect_t *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    return (x < r->x + r->w && r->x < x + w &&
            y < r->y + r->h && r->y < y + h);
}

//Форвард: тип курсора определяется ниже (определен после частичной перерисовки)
static uint32_t glogin_cursor_for(int16_t mx, int16_t my);

//Частичная перерисовка: Только изменившиеся виджеты.
static void glogin_render_partial(int16_t mx, int16_t my)
{
    ugui_canvas_t *c = &ui.canvas;
    const ugui_atlas_img_t *atlas = &ui.atlas;

    //Прямоугольники блит-плана: Виджеты + старый и новый прямоугольники курсора
    ugui_rect_t reg[5];
    int nr = 0;

    //Старый прямоугольник курсора (если он сейчас нарисован в канвасе)
    int32_t orx = 0, ory = 0, orw = 0, orh = 0;
    bool had_cursor = ugui_cursor_current_rect(c, &orx, &ory, &orw, &orh);

    //Новый прямоугольник курсора (куда должен встать в этом кадре)
    int32_t nrx = 0, nry = 0, nrw = 0, nrh = 0;
    if (ui.have_mouse)
    {
        ugui_cursor_screen_rect(mx, my, glogin_cursor_for(mx, my),
                                &nrx, &nry, &nrw, &nrh, c);
    }

    //Курсор надо перекрашивать, если он сдвинулся (в т.ч. сменился тип -
    //у стрелки и I-beam разные горячие точки), либо его зона пересекается
    //с перерисовываемыми виджетами (иначе он остался бы поверх старого текста)
    bool repaint_cursor = had_cursor &&
        ((nrx != orx || nry != ory || nrw != orw || nrh != orh) ||
         (ui.dirty_ed[0] && rect_hit(&ui.ed_login, orx, ory, orw, orh)) ||
         (ui.dirty_ed[1] && rect_hit(&ui.ed_pass, orx, ory, orw, orh)) ||
         (ui.dirty_btn  && rect_hit(&ui.btn_ok,  orx, ory, orw, orh)));

    if (ui.dirty_ed[0]) reg[nr++] = ui.ed_login;
    if (ui.dirty_ed[1]) reg[nr++] = ui.ed_pass;
    if (ui.dirty_btn)   reg[nr++] = ui.btn_ok;

    //Стереть старый курсор из канваса (вернуть фон) - до перерисовки виджетов.
    //Его прямоугольник тоже в блит-план: вне виджетов там теперь чистый фон
    if (repaint_cursor)
    {
        ugui_cursor_erase(c);
        reg[nr].x = orx; reg[nr].y = ory; reg[nr].w = orw; reg[nr].h = orh;
        nr++;
    }

    //Перерисовать изменившиеся виджеты
    if (ui.dirty_ed[0])
    {
        ugui_edit(c, atlas, ui.ed_login.x, ui.ed_login.y, ui.ed_login.w, ui.ed_login.h,
                  ui.name, ui.caret_login, ui.focus == FOCUS_LOGIN, 0);
        ui.dirty_ed[0] = 0;
    }
    if (ui.dirty_ed[1])
    {
        ugui_edit(c, atlas, ui.ed_pass.x, ui.ed_pass.y, ui.ed_pass.w, ui.ed_pass.h,
                  ui.pass, ui.caret_pass, ui.focus == FOCUS_PASS, 1);
        ui.dirty_ed[1] = 0;
    }
    if (ui.dirty_btn)
    {
        ugui_button(c, atlas, ui.btn_ok.x, ui.btn_ok.y, ui.btn_ok.w, ui.btn_ok.h,
                    "Войти", ui.btn_state);
        ui.dirty_btn = 0;
    }

    //Нарисовать курсор в новом месте (запомнит уже свежий фон)
    if (repaint_cursor)
    {
        ugui_cursor_paint(c, &ui.cursors, glogin_cursor_for(mx, my), mx, my);
        if (nrx != orx || nry != ory || nrw != orw || nrh != orh)
        {
            reg[nr].x = nrx; reg[nr].y = nry; reg[nr].w = nrw; reg[nr].h = nrh;
            nr++;
        }
    }

    //Выложить регионы (каждый - с уже вписанным курсором)
    for (int i = 0; i < nr; i++)
    {
        ugui_blit_region(c, reg[i].x, reg[i].y, reg[i].w, reg[i].h);
    }
}

//--- Геометрия-помощники ---

static bool pt_in(const ugui_rect_t *r, int16_t x, int16_t y)
{
    return (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h);
}

//Курсор по контексту: Над полями ввода - I-beam, иначе стрелка
static uint32_t glogin_cursor_for(int16_t mx, int16_t my)
{
    if (pt_in(&ui.ed_login, mx, my) || pt_in(&ui.ed_pass, mx, my))
    {
        return UGUI_CURSOR_IBEAM;
    }
    return UGUI_CURSOR_ARROW;
}

//Состояние кнопки "Войти":
//PRESS при удержании внутри,
//HOVER при наведении или клавиатурном фокусе,
//иначе NORMAL
static void glogin_btn_state_update(int16_t mx, int16_t my, int left_pressed)
{
    int st;
    if (left_pressed && pt_in(&ui.btn_ok, mx, my) && ui.focus == FOCUS_OKBTN)
    {
        st = UGUI_STATE_PRESS;
    }
    else if (pt_in(&ui.btn_ok, mx, my) || ui.focus == FOCUS_OKBTN)
    {
        st = UGUI_STATE_HOVER;
    }
    else
    {
        st = UGUI_STATE_NORMAL;
    }
    if (st != ui.btn_state)
    {
        ui.btn_state = st;
        ui.dirty_btn = 1;
    }
}

//--- Ввод: Клавиатура (raw сканкоды + keymap) ---

//Локальное состояние модификаторов (дублирует kbd_translate.c)
static bool kbd_shift = false;

//Действия клавиатуры
#define ACT_NONE    0
#define ACT_NEXT    1    //TAB/Enter - следующий элемент
#define ACT_SUBMIT  2    //Enter на кнопке "Войти"

//Обработать одно событие. Меняет буферы/фокус и ставит ui.dirty сама
static int glogin_key(uint32_t sc, uint32_t type, locale_keymap_t *km)
{
    if (sc == 0x2A || sc == 0x36)     //Shift
    {
        kbd_shift = (type == 1);
        return ACT_NONE;
    }
    if (type != 1) return ACT_NONE;   //Отпускания не интересуют
    if (sc >= 128) return ACT_NONE;

    //Управляющие клавиши - по сканкодам
    if (sc == 0x0F) return ACT_NEXT;  //TAB
    if (sc == 0x1C)                   //Enter
    {
        return (ui.focus == FOCUS_OKBTN) ? ACT_SUBMIT : ACT_NEXT;
    }
    if (sc == 0x0E)                   //Backspace
    {
        if (ui.focus == FOCUS_LOGIN)
        {
            if (ugui_edit_backspace(ui.name, &ui.caret_login) == 0) ui.dirty_ed[FOCUS_LOGIN] = 1;
        }
        else if (ui.focus == FOCUS_PASS)
        {
            if (ugui_edit_backspace(ui.pass, &ui.caret_pass) == 0) ui.dirty_ed[FOCUS_PASS] = 1;
        }
        return ACT_NONE;
    }

    //Печатные символы: keymap по сканкоду с учетом Shift
    uint32_t cp = kbd_shift ? km->shift[sc] : km->normal[sc];
    if (cp < 0x20 || cp >= 0x10000) return ACT_NONE;

    if (ui.focus == FOCUS_LOGIN)
    {
        if (ui.caret_login < MAX_GLYPHS &&
            ugui_edit_insert(ui.name, MAX_INPUT, &ui.caret_login, cp) == 0)
        {
            ui.dirty_ed[FOCUS_LOGIN] = 1;
        }
    }
    else if (ui.focus == FOCUS_PASS)
    {
        if (ui.caret_pass < MAX_GLYPHS &&
            ugui_edit_insert(ui.pass, MAX_INPUT, &ui.caret_pass, cp) == 0)
        {
            ui.dirty_ed[FOCUS_PASS] = 1;
        }
    }
    return ACT_NONE;
}

//--- Ввод: мышь ---

//Нажатие левой кнопки: Фокус по клику + захват кнопки «Войти»
static void glogin_mouse_press(int16_t mx, int16_t my)
{
    int new_focus = ui.focus;
    if (pt_in(&ui.ed_login, mx, my)) new_focus = FOCUS_LOGIN;
    else if (pt_in(&ui.ed_pass, mx, my)) new_focus = FOCUS_PASS;
    else if (pt_in(&ui.btn_ok, mx, my)) new_focus = FOCUS_OKBTN;

    if (new_focus != ui.focus)
    {
        ui.focus = new_focus;
        ui.dirty_ed[0] = ui.dirty_ed[1] = ui.dirty_btn = 1;
    }
}

//Отпускание левой кнопки: Если была нажата "Войти" и курсор внутри - нажать
static bool glogin_mouse_release(int16_t mx, int16_t my)
{
    bool was = (ui.btn_state == UGUI_STATE_PRESS);
    return was && pt_in(&ui.btn_ok, mx, my);
}

//--- Смена фокуса ---

static void glogin_focus_next(void)
{
    ui.focus = (ui.focus + 1) % 3;
    ui.dirty_ed[0] = ui.dirty_ed[1] = ui.dirty_btn = 1;
}

//--- Действие "Войти" ---

//0 = аутентификация пройдена (креды в out_*), 1 = логин/пароль неверен.
//Сам SYS_LOGIN здесь не зовется: он переключает сессию терминала, и ядро
//сразу спавнит shell - к моменту вызова экран уже должен быть чистым
//(см. success-ветку главного цикла)
static int glogin_check(const char *name, const char *pass,
                        uint32_t *out_uid, uint32_t *out_gid)
{
    if (name[0] == '\0') return 1;

    if (check_user(name, pass, out_uid, out_gid))
    {
        return 0;
    }
    return 1;
}

//Очистка полей после неудачи + фокус на логин
static void glogin_reset_fields(void)
{
    ui.name[0] = '\0';
    ui.pass[0] = '\0';
    ui.caret_login = 0;
    ui.caret_pass = 0;
    ui.focus = FOCUS_LOGIN;
    ui.dirty_ed[0] = ui.dirty_ed[1] = ui.dirty_btn = 1;
}

//--- main ---

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    //Геометрия экрана.
    uint32_t pitch = 0, bpp = 0;
    get_fb_info(&pitch, &bpp, &ui.scr_w, &ui.scr_h);
    if (ui.scr_w == 0 || ui.scr_h == 0)
    {
        ui.scr_w = 1024;
        ui.scr_h = 768;
    }
    if (bpp != 16 && bpp != 24 && bpp != 32)
    {
        printf("glogin: Нужен графический режим 16/24/32bpp (сейчас %u), вход недоступен\n",
               (unsigned)bpp);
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
        printf("glogin: Не удалось загрузить атлас %s\n", atlas_path);
        return 1;
    }
    if (ugui_cursors_load(cursors_path, &ui.cursors) != 0)
    {
        printf("glogin: Не удалось загрузить атлас курсоров %s\n", cursors_path);
        return 1;
    }

    //Канвас на весь экран (cpp = bpp/8: 2 для 16bpp, 3 для 24bpp, 4 для 32bpp)
    if (ugui_canvas_init(&ui.canvas, ui.scr_w, ui.scr_h, bpp / 8) != 0)
    {
        printf("glogin: Не хватило памяти под канвас %ux%u\n",
               (unsigned)ui.scr_w, (unsigned)ui.scr_h);
        return 1;
    }

    //Состояние
    memset(ui.name, 0, sizeof(ui.name));
    memset(ui.pass, 0, sizeof(ui.pass));
    ui.caret_login = 0;
    ui.caret_pass = 0;
    ui.focus = FOCUS_LOGIN;
    ui.btn_state = UGUI_STATE_NORMAL;
    ui.msg[0] = '\0';
    ui.msg_color = C_ACCENT;                  //SGI-оранжевый (kload_screen.h)
    ui.attempts_left = MAX_ATTEMPTS;
    ui.dirty = 1;
    ui.have_mouse = false;

    ui.win_w = 280;
    ui.win_h = 150;
    ui.win_x = (int32_t)((ui.scr_w - ui.win_w) / 2);
    ui.win_y = (int32_t)((ui.scr_h - ui.win_h) / 2);
    if (ui.win_x < 0) ui.win_x = 0;
    if (ui.win_y < 0) ui.win_y = 0;
    glogin_layout();

    //Клавиатура в raw: Сканкоды читаем сами (строчный редактор ядра не нужен)
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);

    //Мышь в центр экрана
    u_mouse_set_pos((int16_t)(ui.scr_w / 2), (int16_t)(ui.scr_h / 2));

    //--- Главный цикл ---
    locale_keymap_t km;
    memset(&km, 0, sizeof(km));

    int16_t  mouse_x = 0, mouse_y = 0;
    uint8_t  last_buttons = 0;
    uint32_t last_blink = 0;

    bool done = false;
    bool ok = false;

    while (!done)
    {
        bool want_submit = false;

        //1) Клавиатура: Вычитать все события ринга
        while (u_kbhit())
        {
            uint32_t ev = u_read_scancode();
            if (ev == 0) break;
            int act = glogin_key(ev & 0xFF, (ev >> 8) & 0xFF, &km);
            if (act == ACT_NEXT) glogin_focus_next();
            else if (act == ACT_SUBMIT) want_submit = true;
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
                if (!(last_buttons & U_MOUSE_BTN_LEFT))
                {
                    glogin_mouse_press(mouse_x, mouse_y);   //клик: фокус
                }
            }
            else if (last_buttons & U_MOUSE_BTN_LEFT)
            {
                if (glogin_mouse_release(mouse_x, mouse_y)) want_submit = true;
            }
            last_buttons = ms.buttons;
        }

        //3) Состояние кнопки "Войти" (наведение/захват/фокус)
        glogin_btn_state_update(mouse_x, mouse_y, (last_buttons & U_MOUSE_BTN_LEFT) ? 1 : 0);

        //4) Нажата "Войти"
        if (want_submit)
        {
            ui.msg[0] = '\0';
            ui.dirty = 1;

            uint32_t uid = 0, gid = 0;
            int r = glogin_check(ui.name, ui.pass, &uid, &gid);
            if (r == 0)
            {
                //Аутентификация пройдена: приветствие, короткая пауза.
                //SYS_LOGIN еще не звали - shell еще не стартовал, гонки нет
                glogin_set_msg("", C_TEXT_BRIGHT);
                int len = 0;
                const char *hi = "Сэнэбти, ";
                while (*hi && len < 52) ui.msg[len++] = *hi++;
                for (int i = 0; ui.name[i] != '\0' && len < 60; i++) ui.msg[len++] = ui.name[i];
                ui.msg[len] = '\0';
                ui.msg_color = C_TEXT_BRIGHT;
                ui.dirty = 1;

                glogin_render();
                if (ui.have_mouse)
                {
                    //Курсор в канвас ДО блита - на экране нет кадра без курсора
                    ugui_cursor_paint(&ui.canvas, &ui.cursors,
                                      glogin_cursor_for(mouse_x, mouse_y), mouse_x, mouse_y);
                }
                ugui_blit_region(&ui.canvas, 0, 0, (int32_t)ui.scr_w, (int32_t)ui.scr_h);
                for (volatile int spin = 0; spin < 8000000; spin++) { }

                //Чистим экран ДО SYS_LOGIN: Матрица консоли сбрасывается, курсор
                //в 0,0, фреймбуфер заливается фоном консоли - и только потом
                //ядро увидит сессию и запустит shell на чистом экране.
                //Чистка после SYS_LOGIN стирала бы уже напечатанный промпт shell
                clear_screen();

                //Вход: Ядро заметит сессию терминала и запустит shell + автозагрузку
                uint32_t su = is_superuser_member(ui.name) ? 1u : 0u;
                if (u_login(uid, gid, su) != 0)
                {
                    //Практически недостижимо (login-gate единственный на терминале)
                    printf("glogin: SYS_LOGIN отклонен ядром\n");
                }

                ok = true;
                done = true;
                break;
            }
            else if (r == 1)
            {
                ui.attempts_left--;
                glogin_set_msg("Логин неверен.", C_ACCENT);
                glogin_reset_fields();
            }
            else
            {
                //SYS_LOGIN больше не зовется до успешной аутентификации,
                //эта ветка означала бы отказ ядра - на всякий случай
                ui.attempts_left = 0;
                glogin_set_msg("Вход отклонен системой.", C_ACCENT);
            }

            if (ui.attempts_left == 0)
            {
                //Попытки кончились - прощание и выход без входа
                glogin_set_msg("Слишком много попыток.", C_ACCENT);
                glogin_render();
                if (ui.have_mouse)
                {
                    ugui_cursor_paint(&ui.canvas, &ui.cursors,
                                      glogin_cursor_for(mouse_x, mouse_y), mouse_x, mouse_y);
                }
                ugui_blit_region(&ui.canvas, 0, 0, (int32_t)ui.scr_w, (int32_t)ui.scr_h);
                for (volatile int spin = 0; spin < 6000000; spin++) { }
                done = true;
                break;
            }
        }

        //5) Мигание каретки: Раз в 20 тиков фаза меняется.
        //Только перерисовка активного поля ввода (188x18 ~ 5 КБ), не всего экрана
        uint32_t blink = (get_ticks() / 20) & 1u;
        if (blink != last_blink)
        {
            last_blink = blink;
            if (ui.focus != FOCUS_OKBTN) ui.dirty_ed[ui.focus] = 1;
        }

        //6) Отрисовка. Полный кадр - только по ui.dirty (старт/сообщения);
        //мигание/ввод/кнопка - частичные регионы; остальное - только курсор
        if (ui.dirty)
        {
            glogin_render();
            if (ui.have_mouse)
            {
                //Курсор в канвас ДО блита: полный кадр сразу с курсором,
                //иначе каждое мигание/сообщение давало кадр без курсора - мерцание
                ugui_cursor_paint(&ui.canvas, &ui.cursors,
                                  glogin_cursor_for(mouse_x, mouse_y), mouse_x, mouse_y);
            }
            ugui_blit_region(&ui.canvas, 0, 0, (int32_t)ui.scr_w, (int32_t)ui.scr_h);
        }
        else if (ui.dirty_ed[0] || ui.dirty_ed[1] || ui.dirty_btn)
        {
            glogin_render_partial(mouse_x, mouse_y);
        }
        else if (ui.have_mouse)
        {
            //Движение мыши без изменений интерфейса:
            //Один блит объединения старого и нового прямоугольников курсора
            ugui_cursor_update(&ui.canvas, &ui.cursors,
                               glogin_cursor_for(mouse_x, mouse_y), mouse_x, mouse_y);
        }

        //7) Keymap перечитывается каждый кадр:
        //Переключение раскладки (Ctrl+Shift в ядре) подхватывается автоматически
        if (u_locale_get_keymap(&km) != 0) memset(&km, 0, sizeof(km));

        yield();
    }

    //Cleanup
    ugui_canvas_free(&ui.canvas);
    ugui_atlas_free(&ui.atlas);
    ugui_atlas_free(&ui.cursors);

    //Выход без входа (попытки кончились):
    //Чистим экран, чтобы консоль осталась на чистом фоне без остатков окна входа
    if (!ok)
    {
        clear_screen();
    }

    return ok ? 0 : 1;
}
