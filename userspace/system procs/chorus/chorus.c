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

//chorus - оконный менеджер SefetOS: Плавающие окна на ugui.

//"Ядро - механизм, WM - логика и композитинг":
//Ядро ведет слоты tty (сетки ячеек с прямоугольниками перерисовки, фокус
//клавиатуры, консоли окон заданного размера).
//chorus регистрируется как WM (делегированный режим), рисует рабочий стол с ярлыками
//и плавающие окна в собственный канвас (ugui, как glogin),
//затем выкладывает измененные горизонтальные полосы на экран
//(SYS_FB_BLIT, полноширинный регион идет напрямую, без staging-буфера).

//Каждое окно chorus - терминал (слот tty 1..N-1):
//- консольные приложения (sekhmet, arcom, cat...) пишут в свой tty обычным образом
//  и не знают про WM, размер консоли окна задается при открытии слота
//  (utty_tty_open_sized, 80x25 для ярлыков) - приложения видят ее через SYS_GET_CONSOLE_GEOMETRY;
//- chorus забирает ячейки сетки (WM_OP_TTY_GET_CELLS) и растеризует их в канвас шрифтом
//  vga-8x8 (тот же модуль font_data, что у ядра)

//Мышь: Клик в окно - поднять наверх и фокус (TTY_SET_FOCUS), перетаскивание за титлбар,
//кнопки close/max в титлбаре, двойной клик по ярлыку - запуск.
//Клавиатура WM - в raw:
//Глобальные хоткеи из таблицы ядра:
//  F2 - новое окно "Терминал" (первый ярлык), F3 - закрыть окно, F5 - фокус по кругу.
//  Остальные события ядро кладет в tty фокуса - их chorus не читает.

//Ярлыки: /config/wm/shortcuts.cfg, секции {shortcut_1}..{shortcut_N}
//  name=/icon=/exec=/cols=/rows=.
//Иконки - PNG в /config/wm/img/.
//Обои и атласы: /config/wm/config.cfg (ключи wallpaper/wallpaper_flag/atlas/
//cursors/shell + новые desktop_bg/term_bg).

#include "../../include/ustd.h"
#include "../../include/umemory.h"
#include "../../include/uconfig.h"
#include "../../include/uimage.h"
#include "../../include/ugui.h"
#include "../../include/mouse.h"
#include "../../include/utty.h"
#include "../../include/uproc.h"
#include "../../include/syscall.h"
#include "../../include/fileattrs.h"
#include "../../../include-kernel/lib.h"

//--- Конфигурация ---

#define WM_CFG_PATH        "/config/wm/config.cfg"
#define WM_SHORTCUTS_PATH  "/config/wm/shortcuts.cfg"
#define ATLAS_DEFAULT      "/config/wm/img/wmatlas.png"
#define CURSORS_DEFAULT    "/config/wm/img/wmcursors.png"
#define WM_DEFAULT_SHELL   "/bin/sekhmet.elf"

//Слоты tty 1..TTY_TERMINALS_COUNT-1 - окна, слот 0 - системная консоль WM
#define WM_MAX_WINDOWS     5
#define SHORTCUTS_MAX      8

//Декор окна (как в ugui.c)
#define CH_TITLE_H         18
#define CH_WBTN_SIZE       14
//Тело окна: 1px рамка + титлбар + 3px бевел PANEL сверху, 3px+1px снизу
#define CH_BODY_TOP        (1 + CH_TITLE_H + 3)
#define CH_BODY_BOTTOM     4
#define CH_BODY_LEFT       4
#define CH_BODY_RIGHT      4

//Ярлыки на рабочем столе
#define SC_STEP_Y          80
#define SC_STEP_X          96
#define SC_MARGIN_X        12
#define SC_MARGIN_Y        14
#define SC_FALLBACK_ICON   48   //размер места под иконку, если PNG не загрузился

//Цвета (0x00RRGGBB)
#define SC_LABEL_BG        0x00203848   //подложка подписи ярлыка
#define SC_LABEL_BG_SEL    0x00205C8C   //выбранный ярлык

//Хоткеи (scancode set 1, type=1 - нажатие)
#define WM_KBD_PRESS       1
#define CH_KEY_F2          0x3C
#define CH_KEY_F3          0x3D
#define CH_KEY_F5          0x3F

//Двойной клик
#define DC_TICKS           36
#define DC_DIST            12

//--- Состояние ---

typedef struct
{
    int      used;
    uint32_t tty_id;
    uint32_t pid;
    char     name[32];              //заголовок титлбара
    //Геометрия (пиксели экрана)
    int32_t  x, y, w, h;
    int32_t  rest_x, rest_y, rest_w, rest_h;   //геометрия до maximize
    int      maximized;
    //Терминал окна
    uint32_t last_gen;             //последняя обработанная итерация изменений сетки
    uint32_t view_cols, view_rows; //размер консоли окна (из WM_OP_TTY_QUERY)
    uint32_t cell_w, cell_h;
    wm_cell_t *cells;              //буфер сетки Ring 3 (view_cols*view_rows ячеек)
    uint32_t cells_cap;
    int32_t  grid_x, grid_y;       //левый верх сетки в канвасе (после последней отрисовки)
    //Кнопки титлбара (после отрисовки декора)
    ugui_rect_t btn_close, btn_max;
    int      btn_hover;            //-1 нет, 0 close, 1 max
    int      btn_press;            //-1 нет (пока удерживается клик)
} chorus_win_t;

typedef struct
{
    char     name[32];
    char     exec[128];
    uint32_t cols, rows;           //размер консоли окна (0 - вся сетка)
    int      have_icon;
    ugui_atlas_img_t icon;
    int32_t  x, y;                 //левый верх иконки на столе
    int32_t  iw, ih;               //размер иконки
} chorus_shortcut_t;

static chorus_win_t      wins[WM_MAX_WINDOWS];
static int               z_order[WM_MAX_WINDOWS];   //индексы wins снизу вверх
static int               z_count = 0;
static chorus_shortcut_t scs[SHORTCUTS_MAX];
static int               sc_count = 0;
static int               sel_sc = -1;               //выбранный ярлык (индекс)

static ugui_canvas_t     cnv;
static ugui_atlas_img_t  atlas;
static ugui_atlas_img_t  cursors;
static uint32_t          scr_w = 1024, scr_h = 768;

static uint8_t          *wp_buf = NULL;        //обои в формате канваса
static uint32_t          wp_pitch = 0;

static uint32_t          cfg_desktop_bg = 0x00183048;
static uint32_t          cfg_term_bg    = 0x00101820;
static char              cfg_shell[128];
static char              cfg_wallpaper[128];
static char              cfg_wallpaper_flag[16];
static char              cfg_atlas[128];
static char              cfg_cursors[128];

//Мышь
static int16_t           mouse_x = 0, mouse_y = 0;
static int               have_mouse = 0;
static uint8_t           last_buttons = 0;
static int               drag_win = -1;
static int32_t           drag_ox, drag_oy;

//Клип кнопок титлбара
static int               press_win = -1;
static int               press_btn = -1;

//Двойной клик по ярлыкам
static int               last_press_sc = -1;
static uint32_t          last_press_ticks = 0;
static int16_t           last_press_x = 0, last_press_y = 0;

//Текстовый курсор focused-окна (рисует сам WM)
static int               cur_shown = 0;
static int               cur_win = -1;
static uint32_t          cur_col = 0, cur_row = 0;
static uint32_t          cur_color = 0x00FFFFFF;
static int32_t           cur_rx = 0, cur_ry = 0, cur_rw = 0, cur_rh = 0;

//Зона перерисовки (горизонтальная полоса канваса)
static int32_t           dmg_y0 = -1, dmg_y1 = -1;

//--- Утилиты ---

static const char *ch_basename(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++)
    {
        if (*p == '/') base = p + 1;
    }
    return base;
}

static bool pt_in(const ugui_rect_t *r, int32_t x, int32_t y)
{
    return (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h);
}

//Кодировать codepoint в UTF-8, вернуть число байт (1..4)
static int ch_utf8_put(char *buf, uint32_t cp)
{
    if (cp < 0x80)         { buf[0] = (char)cp; return 1; }
    if (cp < 0x800)        { buf[0] = (char)(0xC0 | (cp >> 6));
                             buf[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000)      { buf[0] = (char)(0xE0 | (cp >> 12));
                             buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                             buf[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
    buf[0] = (char)(0xF0 | (cp >> 18));
    buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

//--- Зона перерисовки ---

static void dmg_reset(void)
{
    dmg_y0 = -1;
    dmg_y1 = -1;
}

static void dmg_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    (void)x;
    if (h <= 0) return;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t y1 = y + h - 1;
    if (y1 >= (int32_t)scr_h) y1 = (int32_t)scr_h - 1;
    if (y0 > y1) return;
    if (dmg_y0 < 0)
    {
        dmg_y0 = y0;
        dmg_y1 = y1;
    }
    else
    {
        if (y0 < dmg_y0) dmg_y0 = y0;
        if (y1 > dmg_y1) dmg_y1 = y1;
    }
}

static void dmg_all(void)
{
    dmg_y0 = 0;
    dmg_y1 = (int32_t)scr_h - 1;
}

//--- Коллбеки прогресса uimage (пустые) ---

static void ch_ld_start(uint32_t min_val, uint32_t max_val)
{
    (void)min_val;
    (void)max_val;
}

static void ch_ld_step(uint32_t current_point)
{
    (void)current_point;
}

static void ch_ld_stop(void)
{
}

//Коллбеки прогресса uimage: Экран консольный только до регистрации,
//обои грузим молча, прогресс не рисуем
static img_loading_struct_t ch_loading =
{
    ch_ld_start,
    ch_ld_step,
    ch_ld_stop
};

//--- Обои: Формат канваса, выкладка в канвас через memcpy ---

static void wp_load(void)
{
    if (cfg_wallpaper[0] == '\0') return;

    uint32_t mode = 0;
    if (strcmp(cfg_wallpaper_flag, "tile") == 0) mode = 1;
    else if (strcmp(cfg_wallpaper_flag, "stretch") == 0) mode = 2;

    wp_pitch = scr_w * cnv.cpp;
    wp_buf = load_image_to_buffer(cfg_wallpaper, scr_w, scr_h,
                                  cnv.cpp * 8, wp_pitch, mode, &ch_loading);
    if (!wp_buf)
    {
        printf("chorus: Не удалось загрузить обои %s\n", cfg_wallpaper);
    }
}

//Залить полосу канваса фоном (обои или сплошной цвет)
static void wp_band(int32_t y0, int32_t y1)
{
    if (wp_buf)
    {
        size_t rows = (size_t)(y1 - y0 + 1);
        memcpy(cnv.pix + (size_t)y0 * wp_pitch,
               wp_buf + (size_t)y0 * wp_pitch,
               rows * wp_pitch);
    }
    else
    {
        ugui_fill_rect(&cnv, 0, y0, (int32_t)scr_w, y1 - y0 + 1, cfg_desktop_bg);
    }
}

//--- Ярлыки ---

//Загрузить /config/wm/shortcuts.cfg: Нумерованные секции {shortcut_N}
static void load_shortcuts(void)
{
    cfg_file_t *cfg = cfg_open(WM_SHORTCUTS_PATH, FS_OPEN_READ, true);
    if (!cfg) return;

    int per_col = (int)((scr_h - SC_MARGIN_Y * 2) / SC_STEP_Y);
    if (per_col < 1) per_col = 1;

    for (int n = 1; n <= SHORTCUTS_MAX; n++)
    {
        char section[24];
        strcpy(section, "shortcut_");
        uitoa((unsigned int)n, section + strlen(section), 10);

        char name[64];
        if (!cfg_read_string(cfg, section, "name", "", name, sizeof(name))) break;
        if (name[0] == '\0') break;
        if (sc_count >= SHORTCUTS_MAX) break;

        chorus_shortcut_t *sc = &scs[sc_count];
        memset(sc, 0, sizeof(*sc));

        int i = 0;
        for (; name[i] != '\0' && i < 31; i++) sc->name[i] = name[i];
        sc->name[i] = '\0';

        cfg_read_string(cfg, section, "exec", "", sc->exec, sizeof(sc->exec));
        sc->cols = (uint32_t)cfg_read_int(cfg, section, "cols", 0);
        sc->rows = (uint32_t)cfg_read_int(cfg, section, "rows", 0);

        char icon_path[128];
        if (cfg_read_string(cfg, section, "icon", "", icon_path, sizeof(icon_path)) &&
                icon_path[0] != '\0')
        {
            if (ugui_atlas_load(icon_path, &sc->icon) == 0)
            {
                sc->have_icon = 1;
            }
        }

        int col = sc_count / per_col;
        int row = sc_count % per_col;
        sc->x = SC_MARGIN_X + col * SC_STEP_X;
        sc->y = SC_MARGIN_Y + row * SC_STEP_Y;
        sc->iw = sc->have_icon ? (int32_t)sc->icon.w : SC_FALLBACK_ICON;
        sc->ih = sc->have_icon ? (int32_t)sc->icon.h : SC_FALLBACK_ICON;

        sc_count++;
    }
    cfg_close(cfg);
}

static void draw_shortcuts(void)
{
    for (int i = 0; i < sc_count; i++)
    {
        chorus_shortcut_t *sc = &scs[i];

        if (sc->have_icon)
        {
            ugui_tile(&cnv, &sc->icon, 0, 0, sc->iw, sc->ih, sc->x, sc->y);
        }
        else
        {
            //Заглушка: серая плашка с рамкой
            ugui_fill_rect(&cnv, sc->x, sc->y, sc->iw, sc->ih, 0x00303840);
            ugui_fill_rect(&cnv, sc->x, sc->y, sc->iw, 1, 0x00586068);
            ugui_fill_rect(&cnv, sc->x, sc->y + sc->ih - 1, sc->iw, 1, 0x00182028);
            ugui_fill_rect(&cnv, sc->x, sc->y, 1, sc->ih, 0x00586068);
            ugui_fill_rect(&cnv, sc->x + sc->iw - 1, sc->y, 1, sc->ih, 0x00182028);
        }

        //Подпись под иконкой (всегда на подложке - читаемо на любых обоях)
        int32_t lw = ugui_text_width(sc->name);
        int32_t lx = sc->x + (sc->iw - lw) / 2;
        if (lx < 2) lx = 2;
        int32_t ly = sc->y + sc->ih + 3;
        ugui_fill_rect(&cnv, lx - 2, ly - 1, lw + 4, 10,
                       (i == sel_sc) ? SC_LABEL_BG_SEL : SC_LABEL_BG);
        ugui_text(&cnv, lx, ly, sc->name, 0x00FFFFFF);
    }
}

//Ярлык под точкой (прямоугольник иконки + подпись). -1 = мимо
static int sc_at(int16_t mx, int16_t my)
{
    for (int i = 0; i < sc_count; i++)
    {
        chorus_shortcut_t *sc = &scs[i];
        if (mx >= sc->x && mx < sc->x + sc->iw &&
                my >= sc->y && my < sc->y + sc->ih + 14)
        {
            return i;
        }
    }
    return -1;
}

//--- Окна ---

//Индекс окна в wins по слоту tty (или -1)
static int win_by_slot(uint32_t slot)
{
    if (slot == 0 || slot >= WM_MAX_WINDOWS + 1) return -1;
    int idx = (int)slot - 1;
    return wins[idx].used ? -1 : idx;
}

static int win_btn_at(const chorus_win_t *w, int32_t mx, int32_t my)
{
    if (pt_in(&w->btn_close, mx, my)) return 0;
    if (pt_in(&w->btn_max, mx, my)) return 1;
    return -1;
}

//Открыть окно: Слот tty (консоль cols x rows), спавн программы, геометрия.
//sc = NULL - терминал по умолчанию (cfg_shell, вся сетка)
static int open_window(chorus_shortcut_t *sc)
{
    const char *exec = (sc && sc->exec[0] != '\0') ? sc->exec : cfg_shell;
    uint32_t cols = sc ? sc->cols : 0;
    uint32_t rows = sc ? sc->rows : 0;

    int slot = utty_tty_open_sized(WM_TTY_AUTO, cols, rows);
    if (slot < 0) return -1;

    int idx = win_by_slot((uint32_t)slot);
    if (idx < 0)
    {
        utty_tty_close((uint32_t)slot);
        return -1;
    }

    int pid = utty_tty_spawn((uint32_t)slot, exec, NULL);
    if (pid < 0)
    {
        utty_tty_close((uint32_t)slot);
        return -1;
    }

    chorus_win_t *w = &wins[idx];
    memset(w, 0, sizeof(*w));
    w->used   = 1;
    w->tty_id = (uint32_t)slot;
    w->pid    = (uint32_t)pid;

    const char *nm = (sc && sc->name[0] != '\0') ? sc->name : ch_basename(exec);
    int i = 0;
    for (; nm[i] != '\0' && i < 31; i++) w->name[i] = nm[i];
    w->name[i] = '\0';

    //Геометрия консоли окна (как ее увидит приложение)
    wm_tty_info_t info;
    if (utty_tty_query(w->tty_id, 0, &info) == WM_OK)
    {
        w->view_cols = info.cols ? info.cols : 80;
        w->view_rows = info.rows ? info.rows : 25;
        w->cell_w    = info.cell_w ? info.cell_w : 8;
        w->cell_h    = info.cell_h ? info.cell_h : 8;
    }
    else
    {
        w->view_cols = cols ? cols : 80;
        w->view_rows = rows ? rows : 25;
        w->cell_w    = 8;
        w->cell_h    = 8;
    }

    //Буфер сетки под размер консоли окна
    w->cells_cap = w->view_cols * w->view_rows;
    w->cells = (wm_cell_t *)malloc(w->cells_cap * sizeof(wm_cell_t));
    if (!w->cells) w->cells_cap = 0;

    //Размер окна: Сетка + декор. Экран клампит (сетка может обрезаться)
    int32_t ww = (int32_t)(w->view_cols * w->cell_w) + CH_BODY_LEFT + CH_BODY_RIGHT;
    int32_t wh = (int32_t)(w->view_rows * w->cell_h) + CH_BODY_TOP + CH_BODY_BOTTOM;
    if (ww > (int32_t)scr_w) ww = (int32_t)scr_w;
    if (wh > (int32_t)scr_h) wh = (int32_t)scr_h;

    //Каскад позиций
    int used = 0;
    for (int k = 0; k < WM_MAX_WINDOWS; k++)
    {
        if (wins[k].used) used++;
    }
    int32_t nx = 40 + (used % 6) * 28;
    int32_t ny = 28 + (used % 6) * 24;
    if (nx + ww > (int32_t)scr_w) nx = (int32_t)scr_w - ww;
    if (ny + wh > (int32_t)scr_h) ny = (int32_t)scr_h - wh;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;

    w->x = nx;
    w->y = ny;
    w->w = ww;
    w->h = wh;
    w->maximized = 0;
    w->last_gen = 0;
    w->grid_x = 0;
    w->grid_y = 0;
    w->btn_close.x = w->btn_close.y = w->btn_close.w = w->btn_close.h = 0;
    w->btn_max.x = w->btn_max.y = w->btn_max.w = w->btn_max.h = 0;
    w->btn_hover = -1;
    w->btn_press = -1;

    z_order[z_count++] = idx;
    utty_tty_set_focus(w->tty_id);
    dmg_all();
    return idx;
}

static void close_window(int idx)
{
    if (idx < 0 || idx >= WM_MAX_WINDOWS || !wins[idx].used) return;
    chorus_win_t *w = &wins[idx];

    dmg_all();   //Дырка от окна: Под ним чужие пиксели

    uproc_killtree(w->pid);
    utty_tty_close(w->tty_id);

    if (w->cells)
    {
        free(w->cells);
        w->cells = NULL;
    }
    w->used = 0;

    //Убрать из z-порядка
    int zi = 0;
    for (; zi < z_count; zi++)
    {
        if (z_order[zi] == idx) break;
    }
    if (zi < z_count)
    {
        for (int k = zi; k < z_count - 1; k++) z_order[k] = z_order[k + 1];
        z_count--;
    }

    if (cur_win == idx)
    {
        cur_win = -1;
        cur_shown = 0;
    }
    if (drag_win == idx) drag_win = -1;
    if (press_win == idx)
    {
        press_win = -1;
        press_btn = -1;
    }

    //Фокус новому верхнему окну (или системной консоли)
    if (z_count > 0) utty_tty_set_focus(wins[z_order[z_count - 1]].tty_id);
    else             utty_tty_set_focus(0);
}

//Поднять окно наверх и отдать ему фокус
static void raise_window(int idx)
{
    int zi = 0;
    for (; zi < z_count; zi++)
    {
        if (z_order[zi] == idx) break;
    }
    if (zi >= z_count) return;

    if (zi == z_count - 1)
    {
        utty_tty_set_focus(wins[idx].tty_id);
        return;
    }

    //Зона: прежний верхний (откроется его скрытая часть) + поднимаемый
    int old_top = z_order[z_count - 1];
    dmg_rect(wins[old_top].x, wins[old_top].y, wins[old_top].w, wins[old_top].h);

    for (int k = zi; k < z_count - 1; k++) z_order[k] = z_order[k + 1];
    z_order[z_count - 1] = idx;

    dmg_rect(wins[idx].x, wins[idx].y, wins[idx].w, wins[idx].h);
    utty_tty_set_focus(wins[idx].tty_id);
}

//Фокус по кругу: Нижнее окно наверх
static void cycle_focus(void)
{
    if (z_count < 2) return;
    int bottom = z_order[0];
    for (int k = 0; k < z_count - 1; k++) z_order[k] = z_order[k + 1];
    z_order[z_count - 1] = bottom;
    utty_tty_set_focus(wins[bottom].tty_id);
    dmg_all();
}

static void toggle_max(int idx)
{
    chorus_win_t *w = &wins[idx];
    if (!w->maximized)
    {
        w->rest_x = w->x;
        w->rest_y = w->y;
        w->rest_w = w->w;
        w->rest_h = w->h;
        w->x = 0;
        w->y = 0;
        w->w = (int32_t)scr_w;
        w->h = (int32_t)scr_h;
        w->maximized = 1;
    }
    else
    {
        w->x = w->rest_x;
        w->y = w->rest_y;
        w->w = w->rest_w;
        w->h = w->rest_h;
        w->maximized = 0;
    }
    dmg_all();
}

//--- Отрисовка окна ---

//Перерисовать кнопку титлбара в состоянии state (UGUI_STATE_*)
static void draw_winbtn(chorus_win_t *w, int which, int state)
{
    const ugui_rect_t *r = (which == 0) ? &w->btn_close : &w->btn_max;
    int ax = (which == 0) ? 0 : 28;   //close/max в атласе
    if (r->w <= 0) return;
    ugui_tile(&cnv, &atlas, ax, 38 + 14 * state, CH_WBTN_SIZE, CH_WBTN_SIZE, r->x, r->y);
}

static void draw_window(chorus_win_t *w, int is_top)
{
    //Декор: Рамка + титлбар + кнопки + тело PANEL
    ugui_rect_t btns[3];
    ugui_window(&cnv, &atlas, w->x, w->y, w->w, w->h, w->name,
                UGUI_BTN_CLOSE | UGUI_BTN_MAX, is_top, btns);
    w->btn_close = btns[0];
    w->btn_max   = btns[1];

    //Состояния кнопок (hover/press) - только у верхнего окна
    if (is_top)
    {
        for (int b = 0; b < 2; b++)
        {
            int st = (w->btn_press == b) ? 2 : ((w->btn_hover == b) ? 1 : 0);
            if (st != 0) draw_winbtn(w, b, st);
        }
    }

    //Сетка терминала
    uint32_t cols = w->view_cols;
    uint32_t rows = w->view_rows;
    if (cols == 0 || rows == 0 || !w->cells || w->cells_cap < cols * rows) return;

    //Свежие ячейки (одним вызовом: rows*cols <= 128*96)
    if (utty_tty_get_cells(w->tty_id, 0, 0, rows, cols, w->cells, w->cells_cap) < 0) return;

    //Лицо PANEL: (x+4, y+22, w-8, h-26), сетка центрируется в нем
    int32_t fx = w->x + CH_BODY_LEFT;
    int32_t fy = w->y + CH_BODY_TOP;
    int32_t fw = w->w - CH_BODY_LEFT - CH_BODY_RIGHT;
    int32_t fh = w->h - CH_BODY_TOP - CH_BODY_BOTTOM;
    if (fw <= 0 || fh <= 0) return;

    int32_t gw = (int32_t)(cols * w->cell_w);
    int32_t gh = (int32_t)(rows * w->cell_h);
    int32_t gx = fx + (fw - gw) / 2;
    int32_t gy = fy + (fh - gh) / 2;
    if (gx < fx) gx = fx;
    if (gy < fy) gy = fy;
    w->grid_x = gx;
    w->grid_y = gy;

    //Фон терминала под прозрачными ячейками
    ugui_fill_rect(&cnv, gx, gy, gw, gh, cfg_term_bg);

    //Ячейки: пробеги с одинаковой парой (bg, color) - заливка + строка глифов
    char txt[4 * 128 + 1];
    for (uint32_t r = 0; r < rows; r++)
    {
        const wm_cell_t *row = w->cells + (size_t)r * cols;
        int32_t y = gy + (int32_t)(r * w->cell_h);
        uint32_t i = 0;
        while (i < cols)
        {
            uint32_t bg  = row[i].bg;
            uint32_t fgc = row[i].color;
            uint32_t j = i + 1;
            while (j < cols && row[j].bg == bg && row[j].color == fgc) j++;

            int32_t x  = gx + (int32_t)(i * w->cell_w);
            int32_t rw = (int32_t)((j - i) * w->cell_w);
            uint32_t fill = (bg == WM_CELL_TRANSPARENT) ? cfg_term_bg : bg;
            ugui_fill_rect(&cnv, x, y, rw, (int32_t)w->cell_h, fill);

            if (fgc != fill)
            {
                int n = 0;
                for (uint32_t k = i; k < j; k++)
                {
                    uint32_t cp = row[k].codepoint;
                    if (cp == 0 || cp == ' ')
                    {
                        txt[n++] = ' ';
                    }
                    else
                    {
                        n += ch_utf8_put(txt + n, cp);
                    }
                }
                txt[n] = '\0';
                if (n > 0) ugui_text(&cnv, x, y, txt, fgc);
            }
            i = j;
        }
    }

    //Текстовый курсор верхнего окна (мигающий блок)
    if (is_top && cur_shown && cur_win == (int)(w - wins) &&
            cur_col < cols && cur_row < rows)
    {
        int32_t cx = gx + (int32_t)(cur_col * w->cell_w);
        int32_t cy = gy + (int32_t)(cur_row * w->cell_h);
        ugui_fill_rect(&cnv, cx, cy, (int32_t)w->cell_w, (int32_t)w->cell_h, cur_color);
        cur_rx = cx;
        cur_ry = cy;
        cur_rw = (int32_t)w->cell_w;
        cur_rh = (int32_t)w->cell_h;
    }
}

//--- Композитинг ---

//Перерисовать горизонтальную полосу канваса [y0..y1] и выложить ее на экран.
//Курсор всегда попадает в полосу:
//Пиксели под ним перерисуются фоном, и paint() запомнит свежий фон (иначе он запомнил бы сам курсор)
static void composite_band(int32_t y0, int32_t y1)
{
    if (y0 < 0) y0 = 0;
    if (y1 >= (int32_t)scr_h) y1 = (int32_t)scr_h - 1;
    if (y0 > y1) return;

    if (have_mouse)
    {
        int32_t rx, ry, rw, rh;
        ugui_cursor_screen_rect(mouse_x, mouse_y, UGUI_CURSOR_ARROW,
                                &rx, &ry, &rw, &rh, &cnv);
        if (ry < y0) y0 = ry;
        if (ry + rh - 1 > y1) y1 = ry + rh - 1;
        if (y0 < 0) y0 = 0;
        if (y1 >= (int32_t)scr_h) y1 = (int32_t)scr_h - 1;
        if (y0 > y1) return;
    }

    ugui_set_clip(&cnv, 0, y0, (int32_t)scr_w, y1 - y0 + 1);
    wp_band(y0, y1);
    draw_shortcuts();

    for (int zi = 0; zi < z_count; zi++)
    {
        chorus_win_t *w = &wins[z_order[zi]];
        if (w->y > y1 || w->y + w->h <= y0) continue;   //окно вне полосы
        draw_window(w, zi == z_count - 1);
    }
    ugui_reset_clip(&cnv);

    if (have_mouse)
    {
        ugui_cursor_paint(&cnv, &cursors, UGUI_CURSOR_ARROW, mouse_x, mouse_y);
    }

    ugui_blit_region(&cnv, 0, y0, (int32_t)scr_w, y1 - y0 + 1);
}

//--- Ввод: мышь ---

static void handle_press(int16_t mx, int16_t my)
{
    //1) Окна сверху вниз
    for (int zi = z_count - 1; zi >= 0; zi--)
    {
        int idx = z_order[zi];
        chorus_win_t *w = &wins[idx];
        if (mx >= w->x && mx < w->x + w->w && my >= w->y && my < w->y + w->h)
        {
            if (zi != z_count - 1) raise_window(idx);

            int bn = win_btn_at(w, mx, my);
            if (bn >= 0)
            {
                press_win = idx;
                press_btn = bn;
                w->btn_hover = bn;
                w->btn_press = bn;
                const ugui_rect_t *r = (bn == 0) ? &w->btn_close : &w->btn_max;
                dmg_rect(r->x, r->y, r->w, r->h);
            }
            else if (my < w->y + 1 + CH_TITLE_H && !w->maximized)
            {
                //Титлбар: Перетаскивание
                drag_win = idx;
                drag_ox = (int32_t)mx - w->x;
                drag_oy = (int32_t)my - w->y;
            }
            return;
        }
    }

    //2) Ярлыки рабочего стола
    int si = sc_at(mx, my);
    if (si >= 0)
    {
        uint32_t t = get_ticks();
        int is_double = (si == last_press_sc &&
                         t - last_press_ticks <= DC_TICKS &&
                         (mx - last_press_x) <= DC_DIST && (last_press_x - mx) <= DC_DIST &&
                         (my - last_press_y) <= DC_DIST && (last_press_y - my) <= DC_DIST);

        if (sel_sc != si)
        {
            int old = sel_sc;
            sel_sc = si;
            if (old >= 0)
            {
                dmg_rect(scs[old].x, scs[old].y, scs[old].iw, scs[old].ih + 14);
            }
            dmg_rect(scs[si].x, scs[si].y, scs[si].iw, scs[si].ih + 14);
        }

        last_press_sc = si;
        last_press_ticks = t;
        last_press_x = mx;
        last_press_y = my;

        if (is_double)
        {
            open_window(&scs[si]);
            last_press_sc = -1;   //Следующий клик - заново одиночный
        }
        return;
    }

    //3) Пустой рабочий стол: Снять выбор
    if (sel_sc >= 0)
    {
        int old = sel_sc;
        sel_sc = -1;
        dmg_rect(scs[old].x, scs[old].y, scs[old].iw, scs[old].ih + 14);
    }
}

//Удержание кнопки: визуальное нажатие кнопки титлбара только внутри нее
static void handle_hold(int16_t mx, int16_t my)
{
    if (press_win < 0) return;
    chorus_win_t *w = &wins[press_win];
    int bn = win_btn_at(w, mx, my);
    int want = (bn == press_btn) ? press_btn : -1;
    if (w->btn_press != want)
    {
        if (w->btn_press >= 0)
        {
            const ugui_rect_t *r = (w->btn_press == 0) ? &w->btn_close : &w->btn_max;
            dmg_rect(r->x, r->y, r->w, r->h);
        }
        w->btn_press = want;
        if (want >= 0)
        {
            const ugui_rect_t *r = (want == 0) ? &w->btn_close : &w->btn_max;
            dmg_rect(r->x, r->y, r->w, r->h);
        }
    }
}

static void handle_release(int16_t mx, int16_t my)
{
    if (press_win < 0) return;
    int idx = press_win;
    int btn = press_btn;
    press_win = -1;
    press_btn = -1;

    chorus_win_t *w = &wins[idx];
    int bn = win_btn_at(w, mx, my);
    if (bn == btn)
    {
        if (btn == 0) close_window(idx);
        else          toggle_max(idx);
        return;
    }

    //Отпустили мимо кнопки: сброс визуального нажатия
    if (w->btn_press >= 0)
    {
        const ugui_rect_t *r = (w->btn_press == 0) ? &w->btn_close : &w->btn_max;
        dmg_rect(r->x, r->y, r->w, r->h);
        w->btn_press = -1;
    }
}

//Hover кнопок верхнего окна (без удержания)
static void update_btn_hover(void)
{
    if (drag_win >= 0 || z_count == 0) return;
    int idx = z_order[z_count - 1];
    chorus_win_t *w = &wins[idx];
    int bn = win_btn_at(w, mouse_x, mouse_y);
    if (bn != w->btn_hover)
    {
        if (w->btn_hover >= 0)
        {
            const ugui_rect_t *r = (w->btn_hover == 0) ? &w->btn_close : &w->btn_max;
            dmg_rect(r->x, r->y, r->w, r->h);
        }
        w->btn_hover = bn;
        if (bn >= 0)
        {
            const ugui_rect_t *r = (bn == 0) ? &w->btn_close : &w->btn_max;
            dmg_rect(r->x, r->y, r->w, r->h);
        }
    }
}

static void handle_mouse(void)
{
    u_mouse_state_t ms;
    if (u_mouse_poll(&ms) != 0) return;
    have_mouse = 1;

    int16_t nx = ms.x, ny = ms.y;
    uint8_t btn = ms.buttons;

    if (nx != mouse_x || ny != mouse_y)
    {
        //Старый и новый прямоугольники курсора - в зону перерисовки
        int32_t rx, ry, rw, rh;
        ugui_cursor_screen_rect(mouse_x, mouse_y, UGUI_CURSOR_ARROW,
                                &rx, &ry, &rw, &rh, &cnv);
        dmg_rect(rx, ry, rw, rh);
        ugui_cursor_screen_rect(nx, ny, UGUI_CURSOR_ARROW, &rx, &ry, &rw, &rh, &cnv);
        dmg_rect(rx, ry, rw, rh);
        mouse_x = nx;
        mouse_y = ny;
    }

    if (drag_win >= 0)
    {
        chorus_win_t *w = &wins[drag_win];
        if (!(btn & U_MOUSE_BTN_LEFT))
        {
            drag_win = -1;
        }
        else
        {
            int32_t tx = (int32_t)mouse_x - drag_ox;
            int32_t ty = (int32_t)mouse_y - drag_oy;
            if (tx < 0) tx = 0;
            if (ty < 0) ty = 0;
            if (tx + w->w > (int32_t)scr_w) tx = (int32_t)scr_w - w->w;
            if (ty + w->h > (int32_t)scr_h) ty = (int32_t)scr_h - w->h;
            if (tx != w->x || ty != w->y)
            {
                dmg_rect(w->x, w->y, w->w, w->h);
                dmg_rect(tx, ty, w->w, w->h);
                w->x = tx;
                w->y = ty;
            }
        }
        last_buttons = btn;
        return;
    }

    if (btn & U_MOUSE_BTN_LEFT)
    {
        if (!(last_buttons & U_MOUSE_BTN_LEFT)) handle_press(mouse_x, mouse_y);
        else                                    handle_hold(mouse_x, mouse_y);
    }
    else if (last_buttons & U_MOUSE_BTN_LEFT)
    {
        handle_release(mouse_x, mouse_y);
    }
    last_buttons = btn;

    update_btn_hover();
}

//--- Ввод: Клавиатура (только глобальные хоткеи из ринга tty WM) ---

static void handle_keys(void)
{
    while (u_kbhit())
    {
        uint32_t ev = u_read_scancode();
        if (ev == 0) break;
        uint8_t sc = (uint8_t)(ev & 0xFF);
        uint8_t ty = (uint8_t)((ev >> 8) & 0xFF);
        if (ty != WM_KBD_PRESS) continue;

        if (sc == CH_KEY_F2)
        {
            //Новое окно "Терминал" (первый ярлык, без него - shell из конфига)
            open_window(sc_count > 0 ? &scs[0] : NULL);
        }
        else if (sc == CH_KEY_F3)
        {
            if (z_count > 0) close_window(z_order[z_count - 1]);
        }
        else if (sc == CH_KEY_F5)
        {
            cycle_focus();
        }
    }
}

//--- Курсор focused-окна ---

static void update_cursor_state(chorus_win_t *w, const wm_tty_info_t *info)
{
    uint32_t period = info->cursor_period ? info->cursor_period : 40;
    int on = (((info->tick_count / period) & 1u) == 0u) ? 1 : 0;

    uint32_t col = info->cursor_col;
    uint32_t row = info->cursor_row;
    int inside = (col < w->view_cols && row < w->view_rows) ? 1 : 0;
    if (!inside) on = 0;

    if (cur_win == (int)(w - wins) && cur_col == col && cur_row == row && cur_shown == on)
    {
        return;   //без изменений
    }

    //Старый прямоугольник курсора - в зону (там перерисуется ячейка)
    if (cur_shown && cur_win == (int)(w - wins))
    {
        dmg_rect(cur_rx, cur_ry, cur_rw, cur_rh);
    }

    cur_win = (int)(w - wins);
    cur_col = col;
    cur_row = row;
    cur_color = info->fgcolor ? info->fgcolor : 0x00FFFFFF;
    cur_shown = on;

    //Новый прямоугольник: по последней известной геометрии сетки окна
    if (cur_shown)
    {
        cur_rx = w->grid_x + (int32_t)(col * w->cell_w);
        cur_ry = w->grid_y + (int32_t)(row * w->cell_h);
        cur_rw = (int32_t)w->cell_w;
        cur_rh = (int32_t)w->cell_h;
        dmg_rect(cur_rx, cur_ry, cur_rw, cur_rh);
    }
}

//--- Конфиг ---

static void load_config(void)
{
    strcpy(cfg_shell, WM_DEFAULT_SHELL);
    cfg_wallpaper[0] = '\0';
    strcpy(cfg_wallpaper_flag, "stretch");
    strcpy(cfg_atlas, ATLAS_DEFAULT);
    strcpy(cfg_cursors, CURSORS_DEFAULT);

    cfg_file_t *cfg = cfg_open(WM_CFG_PATH, FS_OPEN_READ, true);
    if (!cfg) return;
    cfg_read_string(cfg, "wm", "shell", WM_DEFAULT_SHELL, cfg_shell, sizeof(cfg_shell));
    cfg_read_string(cfg, "wm", "wallpaper", "", cfg_wallpaper, sizeof(cfg_wallpaper));
    cfg_read_string(cfg, "wm", "wallpaper_flag", "stretch", cfg_wallpaper_flag, sizeof(cfg_wallpaper_flag));
    cfg_read_string(cfg, "wm", "atlas", ATLAS_DEFAULT, cfg_atlas, sizeof(cfg_atlas));
    cfg_read_string(cfg, "wm", "cursors", CURSORS_DEFAULT, cfg_cursors, sizeof(cfg_cursors));
    cfg_desktop_bg = cfg_read_hex(cfg, "wm", "desktop_bg", cfg_desktop_bg);
    cfg_term_bg    = cfg_read_hex(cfg, "wm", "term_bg", cfg_term_bg);
    cfg_close(cfg);
}

//--- main ---

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    //Экран
    uint32_t pitch = 0, bpp = 0;
    get_fb_info(&pitch, &bpp, &scr_w, &scr_h);
    if (scr_w == 0 || scr_h == 0)
    {
        scr_w = 1024;
        scr_h = 768;
    }
    if (bpp != 16 && bpp != 24 && bpp != 32)
    {
        printf("chorus: Нужен графический режим 16/24/32bpp (сейчас %u)\n", (unsigned)bpp);
        return 1;
    }

    for (int i = 0; i < WM_MAX_WINDOWS; i++) wins[i].used = 0;
    z_count = 0;
    sc_count = 0;

    load_config();

    if (ugui_atlas_load(cfg_atlas, &atlas) != 0)
    {
        printf("chorus: Не удалось загрузить атлас %s\n", cfg_atlas);
        return 1;
    }
    if (ugui_cursors_load(cfg_cursors, &cursors) != 0)
    {
        printf("chorus: Не удалось загрузить атлас курсоров %s\n", cfg_cursors);
        return 1;
    }

    //Канвас на весь экран (нативный формат экрана)
    if (ugui_canvas_init(&cnv, scr_w, scr_h, bpp / 8) != 0)
    {
        printf("chorus: Не хватило памяти под канвас %ux%u\n",
               (unsigned)scr_w, (unsigned)scr_h);
        return 1;
    }

    load_shortcuts();
    wp_load();

    //Регистрация: экран отныне принадлежит chorus
    if (utty_register() != WM_OK)
    {
        printf("chorus: Регистрация не удалась (уже запущен другой WM? вход не выполнен?)\n");
        return 1;
    }

    //stdin WM - в raw: глобальные хоткеи читаем сами
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);

    uint32_t hotkeys[3] =
    {
        CH_KEY_F2 | (WM_KBD_PRESS << 8),
        CH_KEY_F3 | (WM_KBD_PRESS << 8),
        CH_KEY_F5 | (WM_KBD_PRESS << 8)
    };
    utty_hotkey_set(hotkeys, 3);

    u_mouse_set_pos((int16_t)(scr_w / 2), (int16_t)(scr_h / 2));

    //Первое окно - "Терминал" (первый ярлык)
    if (open_window(sc_count > 0 ? &scs[0] : NULL) < 0)
    {
        utty_unregister();
        printf("chorus: Не удалось создать первое окно\n");
        return 1;
    }

    dmg_all();

    for (;;)
    {
        //1) Глобальные хоткеи
        handle_keys();

        //2) Мышь (фокус/перетаскивание/кнопки/ярлыки)
        handle_mouse();

        //3) Умершие дети: приложение завершилось - окно закрывается
        for (int i = 0; i < WM_MAX_WINDOWS; i++)
        {
            if (wins[i].used && uproc_wait_poll(wins[i].pid) == 0)
            {
                close_window(i);
            }
        }

        //4) Состояние терминалов: изменения сетки + курсор верхнего окна
        for (int zi = 0; zi < z_count; zi++)
        {
            int idx = z_order[zi];
            chorus_win_t *w = &wins[idx];
            wm_tty_info_t info;
            if (utty_tty_query(w->tty_id, 1, &info) != WM_OK) continue;

            if (info.cols && info.rows &&
                    (info.cols != w->view_cols || info.rows != w->view_rows))
            {
                //Размер консоли окна меняется только при открытии слота,
                //но подстрахуемся буфером на случай будущих изменений
                uint32_t need = info.cols * info.rows;
                if (need > w->cells_cap)
                {
                    wm_cell_t *nb = (wm_cell_t *)malloc(need * sizeof(wm_cell_t));
                    if (nb)
                    {
                        if (w->cells) free(w->cells);
                        w->cells = nb;
                        w->cells_cap = need;
                    }
                }
                w->view_cols = info.cols;
                w->view_rows = info.rows;
                w->cell_w = info.cell_w ? info.cell_w : w->cell_w;
                w->cell_h = info.cell_h ? info.cell_h : w->cell_h;
                dmg_rect(w->x, w->y, w->w, w->h);
            }

            if (info.dirty_generation != w->last_gen)
            {
                w->last_gen = info.dirty_generation;
                dmg_rect(w->x, w->y, w->w, w->h);
            }

            if (zi == z_count - 1)
            {
                update_cursor_state(w, &info);
            }
        }

        //5) Перерисовка накопленной зоны
        if (dmg_y0 >= 0)
        {
            composite_band(dmg_y0, dmg_y1);
            dmg_reset();
        }

        yield();
    }

    ugui_canvas_free(&cnv);
    ugui_atlas_free(&atlas);
    ugui_atlas_free(&cursors);
    return 0;
}
