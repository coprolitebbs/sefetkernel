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

//"Ядро - механизм, WM - логика и композинг":
//Ядро ведет слоты tty (сетки ячеек с прямоугольниками перерисовки, фокус
//клавиатуры, консоли окон заданного размера).
//chorus регистрируется как WM (делегированный режим), рисует рабочий стол с ярлыками
//и плавающие окна в собственный канвас (из библиотеки ugui),
//затем выкладывает измененные горизонтальные полосы на экран

//Каждое окно chorus - терминал (слот tty 1..N-1):
//- консольные приложения (sekhmet, arcom, cat...) пишут в свой tty обычным образом
//  и не знают про WM, размер консоли окна задается при открытии слота
//  (utty_tty_open_sized, 80x25 для ярлыков) - приложения видят ее через SYS_GET_CONSOLE_GEOMETRY.
//- chorus забирает ячейки сетки (фолбэк - WM_OP_TTY_GET_CELLS) и растеризует их в канвас шрифтом
//  vga-8x8 (тот же модуль font_data, что у ядра)

//GUI-окна (канал клиент -> WM, WM_OP_WIN_*):
//- клиент (skelapp и т.п.) рисует клиентскую область окна в собственный канвас и выкладывает его
//  в ядерный буфер GUI-слота (WIN_PUT), chorus находит слоты (WIN_QUERY),
//  забирает пиксели (WIN_GET) и композирует вокруг них стандартный декор (заголовок/кнопки).
//- события мыши (координаты контента) и фокуса chorus кладет в кольцо слота
//  (WIN_PUSH_EVENTS), клавиатура идет в tty клиента (фокус -> owner_tty).
//- смерть клиента закрывает слот в ядре - chorus закрывает окно

//Мышь: Клик в окно - поднять наверх и фокус (TTY_SET_FOCUS), перетаскивание за заголовок окна,
//кнопки close/max в заголовке, двойной клик по ярлыку - запуск.
//Клавиатура WM - в raw:
//Глобальные хоткеи из таблицы ядра:
//  F2 - новое окно "Терминал" (первый ярлык), F3 - закрыть окно, F5 - фокус по кругу.
//  Остальные события ядро кладет в tty фокуса - их chorus не читает.

//Ярлыки: /config/wm/shortcuts.cfg, секции {shortcut_1}..{shortcut_N}
//  name=/icon=/exec=/cols=/rows=.
//Иконки - PNG в /config/wm/img/.
//Обои и атласы: /config/wm/config.cfg (ключи wallpaper/wallpaper_flag/atlas/
//cursors/shell + desktop_bg/term_bg/outline_drag).
//Фон терминалов: /config/boot/boot.cfg {console} bgcolor - тот же цвет, что ядро грузит в
//console_bgcolor (терминальное окно выглядит как консоль ядра).
//параметр term_bg в /config/wm/config.cfg перекрывает его (тема WM).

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
#define BOOT_CFG_PATH      "/config/boot/boot.cfg"
#define ATLAS_DEFAULT      "/config/wm/img/wmatlas.png"
#define CURSORS_DEFAULT    "/config/wm/img/wmcursors.png"
#define WM_DEFAULT_SHELL   "/bin/sekhmet.elf"

//Слоты tty 1..TTY_TERMINALS_COUNT-1 - окна, слот 0 - системная консоль WM
#define WM_MAX_WINDOWS     5
#define SHORTCUTS_MAX      8

//Декор окна (как в ugui.c)
#define CH_TITLE_H         18
#define CH_WBTN_SIZE       14
//Тело окна: 1px рамка + заголовок + 3px фаска PANEL сверху, 3px+1px снизу
#define CH_BODY_TOP        (1 + CH_TITLE_H + 3)
#define CH_BODY_BOTTOM     4
#define CH_BODY_LEFT       4
#define CH_BODY_RIGHT      4
//Минимальный размер контента GUI-окна (виджеты skelapp рассчитаны на него)
#define CH_GUI_MIN_W       96
#define CH_GUI_MIN_H       64
//Пределы видимой сетки консоли (как CONSOLE_COLS/ROWS в kconsole.h)
#define CH_CONSOLE_COLS    128
#define CH_CONSOLE_ROWS    96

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

//Двойной клик по ярлыкам
//Окно двойного клика в миллисекундах: ключ wm/double_click_ms
//в /config/wm/config.cfg, пересчитывается в тики таймера при загрузке
//конфига (1 тик PIT = 10 мс).
//Пиксельная дистанция между нажатиями не проверяется:
//Ярлык определяется попаданием обоих нажатий в один и тот же ярлык
//(габарит = иконка + подложка подписи), этого достаточно.
//Разброс позиций пишется в отладочный лог (dx/dy) для диагностики
#define DC_MS_DEFAULT      500
#define DC_MS_MIN          30
#define DC_MS_MAX          1500

//--- Состояние ---

typedef struct
{
    int      used;
    uint32_t tty_id;
    uint32_t pid;
    //Счетчик подряд идущих сканов PROC_OP_LIST, в которых pid не найден.
    //Окно закрывается только после CH_PROC_MISS_MAX подтверждений
    uint32_t miss;
    char     name[32];              //заголовок окна
    //Геометрия (пиксели экрана)
    int32_t  x, y, w, h;
    int32_t  rest_x, rest_y, rest_w, rest_h;   //геометрия до maximize
    int      maximized;
    //Терминал окна
    uint32_t last_gen;             //последняя обработанная версия изменений сетки
    uint32_t view_cols, view_rows; //размер консоли окна (из WM_OP_TTY_QUERY)
    uint32_t cell_w, cell_h;
    wm_cell_t *cells;              //буфер сетки Ring 3 (view_cols*view_rows ячеек)
    uint32_t cells_cap;
    uint32_t tty_sh_va;            //разделяемая сетка: база окна заголовка+сетки
                                   //в Ring 3 (0 - нет, ячейки через TTY_GET_CELLS),
                                   //ячейки/курсор/версия читаются из памяти напрямую
    int32_t  grid_x, grid_y;       //левый верх сетки в канвасе (после последней отрисовки)
    //GUI-окно (канал клиент -> WM): gui != 0, tty_id = tty клиента (фокус клавиатуры)
    int      gui;
    uint32_t win_id;               //GUI-слот (1..WM_GUI_MAX)
    uint32_t gui_w, gui_h;         //размер контента
    uint32_t gui_cpp;
    uint8_t *gui_buf;              //Ring 3 копия контента (gui_w*gui_h*gui_cpp),
                                   //разделяемый канвас - NULL, читаем слот напрямую
    uint32_t sh_va;                //база разделяемого окна слота (0 = ядерный буфер,
                                   //контент только через WIN_GET)
    uint32_t gui_gen_src;          //версия из последнего скана (WIN_SCAN)
    uint32_t gui_gen_copied;       //версия, скопированная в gui_buf (0 = никогда)
    int      gui_have;             //контент уже копировался
    uint32_t gui_dmg_x, gui_dmg_y, gui_dmg_w, gui_dmg_h;   //bbox слота (координаты контента)
    int32_t  ev_mx, ev_my;         //последнее запушенное событие мыши (не дублировать)
    uint32_t ev_btn;
    int      ev_focus;             //последнее запушенное состояние фокуса (-1 неизвестно)
    //Кнопки заголовка (после отрисовки декора)
    ugui_rect_t btn_close, btn_max;
    int      btn_hover;            //-1 нет, 0 close, 1 max
    int      btn_press;            //-1 нет (пока удерживается клик)
} chorus_win_t;

typedef struct
{
    char     name[32];
    char     exec[128];
    uint32_t cols, rows;           //размер консоли окна (0 - вся сетка)
    int      gui;                  //1 = GUI-приложение: без окна терминала
    int      have_icon;
    ugui_atlas_img_t icon;
    int32_t  x, y;                 //левый верх иконки на столе
    int32_t  iw, ih;               //размер иконки
    int32_t  lw;                   //ширина подписи в пикселях (считается один раз при загрузке)
} chorus_shortcut_t;

//Скрытые процессы GUI-ярлыков: Слот tty выделен, но окна у него нет
//(окно откроется, когда клиент объявит GUI-слот.
//Процесс помер - слот закрывается)
typedef struct
{
    int      used;
    uint32_t pid;
    uint32_t slot;
    uint32_t miss;                  //подряд идущие сканы без pid (см. wins[].miss)
} chorus_bgproc_t;

static chorus_win_t      wins[WM_MAX_WINDOWS];
static int               z_order[WM_MAX_WINDOWS];   //индексы wins снизу вверх
static int               z_count = 0;
static chorus_shortcut_t scs[SHORTCUTS_MAX];
static chorus_bgproc_t   bgprocs[SHORTCUTS_MAX];    //скрытые процессы GUI-ярлыков
static int               sc_count = 0;
static int               sel_sc = -1;               //выбранный ярлык (индекс)

static ugui_canvas_t     cnv;
static ugui_atlas_img_t  atlas;
static ugui_atlas_img_t  cursors;
static uint32_t          scr_w = 1024, scr_h = 768;

static uint8_t          *wp_buf = NULL;        //обои в формате канваса
static uint32_t          wp_pitch = 0;

//Прямой вывод в Linear FrameBuffer: Видеопамять, замапленная ядром в Ring 3
//(WM_OP_FB_MAP после регистрации). Не NULL - композитинг пишется в LFB
//напрямую,
//Если фоллбеком вернулся NULL, отрисовка пойдет через вывод регионов через SYS_FB_BLIT (если не замапилось).
//Строки LFB адресуются fb_pitch (xres_virtual может быть шире видимого)
static uint8_t          *fb_va = NULL;
static uint32_t          fb_pitch = 0;

//Разделяемая мышь: Страница состояния курсора, замапленная ядром (WM_OP_MOUSE_MAP после регистрации).
//Не NULL - x/y/buttons читаются из заголовка,
//Если фоллбеком вернулся NULL, SYS_MOUSE_POLL каждый кадр (очевидно, не замапилось).
//Страница правится ядром по тику таймера - версия до/после чтения обязана реально перечитаться
static const volatile wm_mouse_shdr_t *mouse_sh = NULL;

//Разделяемая клавиатура:
//Страница-зеркало очереди клавиатуры tty chorus (WM_OP_KBD_MAP).
//Если результат не NULL - SYS_KBD_HIT зовется только при press_count != 0.
//NULL - SYS_KBD_HIT каждый проход
static const volatile wm_kbd_shdr_t *kbd_sh = NULL;

//Разделяемая сводка GUI-слотов:
//Страница-зеркало множества слотов (WM_OP_STATE_MAP).
//Не NULL - WIN_SCAN зовется только при смене версии снимка (или при наличии открытых legacy-слотов
//с ядерным буфером - их контент виден только через WIN_SCAN).
//NULL - WIN_SCAN каждый проход
static const volatile wm_state_shdr_t *state_sh = NULL;
//Поколение снимка, обработанное в последнем проходе gui_scan
static uint32_t state_sh_gen = 0;

static uint32_t          cfg_desktop_bg = 0x00183048;
//Фон под прозрачными ячейками сетки терминала:
//дефолт - /config/boot/boot.cfg {console} bgcolor (цвет системной консоли,
//загружается в load_config,
//0x00101820 - фолбэк, если boot.cfg не найден),
//параметр term_bg в /config/wm/config.cfg перекрывает его
static uint32_t          cfg_term_bg    = 0x00101820;
//Контурный режим перетаскивания/ресайза:
//Пока окно тащат или меняют размер, рисуется только его рамка - окно целиком не перерисовывается.
//Ключ [wm] outline_drag в /config/wm/config.cfg (1 = вкл)
static int               cfg_outline_drag = 1;
//Окно двойного клика ярлыков в тиках таймера (1 тик PIT = 10 мс):
//считается из ключа wm/double_click_ms в /config/wm/config.cfg
static uint32_t          cfg_dbl_ticks = DC_MS_DEFAULT / 10;
static char              cfg_shell[128];
static char              cfg_wallpaper[128];
static char              cfg_wallpaper_flag[16];
static char              cfg_atlas[128];
static char              cfg_cursors[128];
//Отладочный лог /chorus.log (config.cfg wm/debug_log, дефолт 0 - выключен)
static int               cfg_debug_log = 0;

//Мышь
static int16_t           mouse_x = 0, mouse_y = 0;
static int               have_mouse = 0;
static uint8_t           last_buttons = 0;
static int               drag_win = -1;
static int32_t           drag_ox, drag_oy;

//Клип кнопок заголовка
static int               press_win = -1;
static int               press_btn = -1;

//GUI-окно, в котором началось удержание кнопки мыши
//(доставка событий продолжается, пока курсор вне окна, сбрасывается при отпускании)
static int               gui_grab = -1;

//Ресайз окна за уголок (правый нижний угол):
static int               rsz_win = -1;
static int32_t           rsz_dx, rsz_dy;       //Смещение курсора от правого/нижнего края

//Контур перетаскивания/ресайза (XOR поверх канваса):
//Показывается в фазе перерисовки (после композинга), гасится повторным XOR.
//Пока контур виден, геометрия окна не меняется - финальные координаты применяются на отпускании
static int               rub_shown = 0;
static int32_t           rub_x, rub_y, rub_w, rub_h;

//Предварительная геометрия перетаскивания (позиция) и ресайза (размер окна
//или контента GUI-окна):
//Копится в handle_mouse, применяется при отпускании
static int32_t           rub_drag_x, rub_drag_y;
static int               rub_drag_have = 0;
static int32_t           rub_rsz_w, rub_rsz_h;      //размер окна (рамка минус декор)
static uint32_t          rub_rsz_cw, rub_rsz_chh;   //размер контента GUI-окна
static uint32_t          rub_rsz_cols, rub_rsz_rows;//размер консоли терминала
static int               rub_rsz_have = 0;

//Окно с подсвеченным уголком (курсор над углом)
static int               grip_hover = -1;

//Шаг ресайза GUI-окна за уголок в пикселях:
//Каждый шаг ресайза - перевыделение буфера слота в ядре,
//перевыделение канваса клиента и его полная перерисовка,
//поэтому двигаем окно квантами, а не на каждый пиксель курсора
#define CH_GUI_RSZ_STEP   8

//Текущая форма курсора (стрелка/перемещение/ресайз)
static uint32_t          cur_cursor = UGUI_CURSOR_ARROW;

//Двойной клик по ярлыкам
static int               last_press_sc = -1;
//Тиковая метка последнего нажатия:
//На странице мыши это тик, в котором ядро учло нажатие - окно двойного клика не растягивается
//задержками цикла WM и спавнами (блокировка планировщика)
static uint32_t          last_press_ticks = 0;
static int16_t           last_press_x = 0, last_press_y = 0;
//Срез счетчика нажатий левой кнопки (поле press_seq разделяемой страницы мыши
static uint32_t          last_press_seq = 0;

//Текстовый курсор focused-окна (рисует сам WM)
static int               cur_shown = 0;
static int               cur_win = -1;
static uint32_t          cur_col = 0, cur_row = 0;
static uint32_t          cur_color = 0x00FFFFFF;
static int32_t           cur_rx = 0, cur_ry = 0, cur_rw = 0, cur_rh = 0;

//Зона перерисовки:
//Список прямоугольников повреждения (до DMG_MAX)
#define DMG_MAX            16

static ugui_rect_t       dmg_r[DMG_MAX];
static int               dmg_n = 0;

//--- Хелперы ---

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
    dmg_n = 0;
}

//Добавить прямоугольник в зону:
//Пересекающиеся и примыкающие прямоугольники сливаются (каскадно),
//при переполнении таблицы с самым мелким из списка
static void dmg_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0) return;
    int32_t x0 = x, y0 = y, x1 = x + w - 1, y1 = y + h - 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= (int32_t)scr_w) x1 = (int32_t)scr_w - 1;
    if (y1 >= (int32_t)scr_h) y1 = (int32_t)scr_h - 1;
    if (x0 > x1 || y0 > y1) return;

    //Каскадное слияние:
    //Пересекшийся прямоугольник удаляется из списка
    for (;;)
    {
        int hit = -1;
        for (int i = 0; i < dmg_n; i++)
        {
            const ugui_rect_t *r = &dmg_r[i];
            if (x0 <= r->x + r->w && r->x <= x1 &&
                    y0 <= r->y + r->h && r->y <= y1)
            {
                int32_t nx0 = (r->x < x0) ? r->x : x0;
                int32_t ny0 = (r->y < y0) ? r->y : y0;
                int32_t nx1 = (r->x + r->w - 1 > x1) ? r->x + r->w - 1 : x1;
                int32_t ny1 = (r->y + r->h - 1 > y1) ? r->y + r->h - 1 : y1;
                x0 = nx0;
                y0 = ny0;
                x1 = nx1;
                y1 = ny1;
                for (int k = i; k < dmg_n - 1; k++) dmg_r[k] = dmg_r[k + 1];
                dmg_n--;
                hit = 1;
                break;
            }
        }
        if (hit < 0) break;
    }

    if (dmg_n < DMG_MAX)
    {
        dmg_r[dmg_n].x = x0;
        dmg_r[dmg_n].y = y0;
        dmg_r[dmg_n].w = x1 - x0 + 1;
        dmg_r[dmg_n].h = y1 - y0 + 1;
        dmg_n++;
        return;
    }

    //Таблица полна: Новый прямоугольник сливается с самым мелким
    int smi = 0;
    uint32_t marea = 0xFFFFFFFFu;
    for (int i = 0; i < DMG_MAX; i++)
    {
        uint32_t area = (uint32_t)dmg_r[i].w * (uint32_t)dmg_r[i].h;
        if (area < marea)
        {
            marea = area;
            smi = i;
        }
    }
    int32_t nx0 = (dmg_r[smi].x < x0) ? dmg_r[smi].x : x0;
    int32_t ny0 = (dmg_r[smi].y < y0) ? dmg_r[smi].y : y0;
    int32_t nx1 = (dmg_r[smi].x + dmg_r[smi].w - 1 > x1) ? dmg_r[smi].x + dmg_r[smi].w - 1 : x1;
    int32_t ny1 = (dmg_r[smi].y + dmg_r[smi].h - 1 > y1) ? dmg_r[smi].y + dmg_r[smi].h - 1 : y1;
    dmg_r[smi].x = nx0;
    dmg_r[smi].y = ny0;
    dmg_r[smi].w = nx1 - nx0 + 1;
    dmg_r[smi].h = ny1 - ny0 + 1;
}

static void dmg_all(void)
{
    dmg_rect(0, 0, (int32_t)scr_w, (int32_t)scr_h);
}

//--- Контур перетаскивания/ресайза ---

//Инвертировать горизонтальный отрезок канваса (XOR всех байтов пикселя)
static void rub_xor_span(int32_t x0, int32_t x1, int32_t y)
{
    if (y < 0 || y >= (int32_t)scr_h) return;
    if (x0 < 0) x0 = 0;
    if (x1 >= (int32_t)scr_w) x1 = (int32_t)scr_w - 1;
    if (x0 > x1) return;
    const uint8_t *row = cnv.pix + (size_t)y * cnv.w * cnv.cpp;
    for (int32_t x = x0; x <= x1; x++)
    {
        uint8_t *p = (uint8_t *)row + (size_t)x * cnv.cpp;
        for (uint32_t b = 0; b < cnv.cpp; b++) p[b] ^= 0xFF;
    }
}

//XOR периметра прямоугольника (рамка толщиной 2 пикселя) в канвасе
static void rub_xor_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w < 4 || h < 4) return;
    rub_xor_span(x, x + w - 1, y);
    rub_xor_span(x, x + w - 1, y + 1);
    rub_xor_span(x, x + w - 1, y + h - 2);
    rub_xor_span(x, x + w - 1, y + h - 1);
    for (int32_t yy = y + 2; yy <= y + h - 3; yy++)
    {
        rub_xor_span(x, x + 1, yy);
        rub_xor_span(x + w - 2, x + w - 1, yy);
    }
}

//Выложить регион канваса на экран.
//Прямой LFB: Построчный memcpy в видеопамять - ядро пиксели не видит.
//pitch LFB может отличаться от канваса, границы уже обрезаны вызывающим (region всегда внутри экрана).
//Иначе (фолбэк) - ugui_blit_region (SYS_FB_BLIT)
static void ch_screen_blit(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0) return;
    if (fb_va)
    {
        for (int32_t yy = 0; yy < h; yy++)
        {
            memcpy(fb_va + (size_t)(y + yy) * fb_pitch + (size_t)x * cnv.cpp,
                   cnv.pix + ((size_t)(y + yy) * cnv.w + (size_t)x) * cnv.cpp,
                   (size_t)w * cnv.cpp);
        }
        return;
    }
    ugui_blit_region(&cnv, x, y, w, h);
}

//Выложить регион на экран с обрезкой по границам
//(ugui_blit_region отказывается от регионов вне канваса, а контур может выходить за экран)
static void rub_blit(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int32_t)scr_w) w = (int32_t)scr_w - x;
    if (y + h > (int32_t)scr_h) h = (int32_t)scr_h - y;
    if (w <= 0 || h <= 0) return;
    ch_screen_blit(x, y, w, h);
}

//Выложить на экран периметр прямоугольника (рамка 2px)
static void rub_blit_frame(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w < 4 || h < 4) return;
    rub_blit(x, y, w, 2);
    rub_blit(x, y + h - 2, w, 2);
    rub_blit(x, y + 2, 2, h - 4);
    rub_blit(x + w - 2, y + 2, 2, h - 4);
}

//Показать контур (x,y,w,h - экранные координаты рамки окна)
static void rubber_show(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w < 4 || h < 4) return;
    rub_xor_rect(x, y, w, h);
    rub_blit_frame(x, y, w, h);
    rub_shown = 1;
    rub_x = x;
    rub_y = y;
    rub_w = w;
    rub_h = h;
}

//Скрыть контур (повторный XOR), если показан
static void rubber_hide(void)
{
    if (!rub_shown) return;
    rub_xor_rect(rub_x, rub_y, rub_w, rub_h);
    rub_blit_frame(rub_x, rub_y, rub_w, rub_h);
    rub_shown = 0;
}

//Показан ли контур и пересекается ли его рамка с регионом [x0..x1]x[y0..y1]
static bool rubber_hits(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (!rub_shown) return false;
    return (x0 <= rub_x + rub_w && rub_x <= x1 &&
            y0 <= rub_y + rub_h && rub_y <= y1);
}

//Показать/переставить/спрятать контур по текущему состоянию drag/rsz.
//Вызывается в конце фазы перерисовки:
//композер восстанавливает фон (пряча контур, если задел его рамку),
//контур рисуется поверх последним
static void rubber_update(void)
{
    if (cfg_outline_drag && drag_win >= 0 && wins[drag_win].used)
    {
        chorus_win_t *w = &wins[drag_win];
        int32_t nx = rub_drag_have ? rub_drag_x : w->x;
        int32_t ny = rub_drag_have ? rub_drag_y : w->y;
        if (!rub_shown || nx != rub_x || ny != rub_y)
        {
            rubber_hide();
            rubber_show(nx, ny, w->w, w->h);
        }
        return;
    }
    if (cfg_outline_drag && rsz_win >= 0 && wins[rsz_win].used && rub_rsz_have)
    {
        chorus_win_t *w = &wins[rsz_win];
        if (!rub_shown || rub_rsz_w != rub_w || rub_rsz_h != rub_h ||
                w->x != rub_x || w->y != rub_y)
        {
            rubber_hide();
            rubber_show(w->x, w->y, rub_rsz_w, rub_rsz_h);
        }
        return;
    }
    rubber_hide();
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

//Коллбеки прогресса uimage:
//Экран консольный только до регистрации, обои грузим молча, прогресс не рисуем
static img_loading_struct_t ch_loading =
{
    ch_ld_start,
    ch_ld_step,
    ch_ld_stop
};

//--- Отладочный лог в файл (включается ключом debug_log в config.cfg,
//по умолчанию выключен: Записи в файл на горячем пути мыши/ресайза -
//это файловые системные вызовы на каждый клик) ---

static int ch_dbg_fd = -1;

//Лог заглушен запросом останова (WM_KBD_EV_SHUTDOWN):
//halt уперся в открытый /chorus.log - держатель закрывает его сам и больше не открывает,
//иначе halt будет блокироваться вечно.
//Если останов отменили - живем дальше без файла (debug-фича, не больше)
static int ch_dbg_closed = 0;

//Диагностика: строка идет в файл /chorus.log.

static void ch_dbg(const char *s)
{
    if (!cfg_debug_log || ch_dbg_closed) return;
    if (ch_dbg_fd < 0)
    {
        ch_dbg_fd = open("/chorus.log", FS_OPEN_WRITE | FS_OPEN_CREATE | FS_OPEN_APPEND);
        if (ch_dbg_fd < 0)
        {
            //Файловый лог недоступен - жалуемся один раз и дальше молчим
            ch_dbg_fd = -2;
        }
    }
    if (ch_dbg_fd >= 0)
    {
        int wr = u_write(ch_dbg_fd, s, strlen(s));
        if (wr < 0)
        {
            //Запись провалилась (нет места?) - дальше молчим,
            //чтобы не крутить бесконечные попытки записи
            ch_dbg_fd = -2;
        }
    }
}

//Закрыть лог по запросу останова (halt уперся в открытый /chorus.log):
//Последняя строка пишется до закрытия, дальше лог не открывается
static void ch_dbg_halt_log(void)
{
    ch_dbg("chorus: Лог закрыт по запросу останова\n");
    if (ch_dbg_fd >= 0)
    {
        close(ch_dbg_fd);
        ch_dbg_fd = -1;
    }
    ch_dbg_closed = 1;
}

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

//Залить прямоугольник канваса фоном (обои копией строк или сплошной цвет)
static void wp_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (wp_buf)
    {
        size_t off = (size_t)x0 * cnv.cpp;
        size_t rowbytes = (size_t)(x1 - x0 + 1) * cnv.cpp;
        for (int32_t y = y0; y <= y1; y++)
        {
            memcpy(cnv.pix + (size_t)y * wp_pitch + off,
                   wp_buf + (size_t)y * wp_pitch + off,
                   rowbytes);
        }
    }
    else
    {
        ugui_fill_rect(&cnv, x0, y0, x1 - x0 + 1, y1 - y0 + 1, cfg_desktop_bg);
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
        sc->gui  = (cfg_read_int(cfg, section, "gui", 0) != 0);

        char icon_path[128];
        if (cfg_read_string(cfg, section, "icon", "", icon_path, sizeof(icon_path)) &&
                icon_path[0] != '\0')
        {
            if (ugui_atlas_load(icon_path, &sc->icon) == 0)
            {
                sc->have_icon = 1;
            }
        }

        //Ширина подписи считается один раз при загрузке
        sc->lw = ugui_text_width(sc->name);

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

//Ярлыки на видимом регионе перерисовки (bx0..bx1, by0..by1):
//Ярлыки вне региона пропускаются целиком
static void draw_shortcuts(int32_t bx0, int32_t by0, int32_t bx1, int32_t by1)
{
    for (int i = 0; i < sc_count; i++)
    {
        chorus_shortcut_t *sc = &scs[i];

        //Габарит ярлыка: иконка + подложка подписи (может выступать шире иконки)
        int32_t lx = sc->x + (sc->iw - sc->lw) / 2;
        if (lx < 2) lx = 2;
        int32_t sx0 = (sc->x < lx - 2) ? sc->x : lx - 2;
        int32_t sx1 = (sc->x + sc->iw > lx + sc->lw + 2)
                      ? sc->x + sc->iw : lx + sc->lw + 2;
        int32_t sy0 = sc->y;
        int32_t sy1 = sc->y + sc->ih + 3 + 10;
        if (sx0 > bx1 || sx1 < bx0 || sy0 > by1 || sy1 < by0) continue;

        if (sc->have_icon)
        {
            ugui_tile(&cnv, &sc->icon, 0, 0, sc->iw, sc->ih, sc->x, sc->y);
        }
        else
        {
            //Заглушка: Серая плашка с рамкой
            ugui_fill_rect(&cnv, sc->x, sc->y, sc->iw, sc->ih, 0x00303840);
            ugui_fill_rect(&cnv, sc->x, sc->y, sc->iw, 1, 0x00586068);
            ugui_fill_rect(&cnv, sc->x, sc->y + sc->ih - 1, sc->iw, 1, 0x00182028);
            ugui_fill_rect(&cnv, sc->x, sc->y, 1, sc->ih, 0x00586068);
            ugui_fill_rect(&cnv, sc->x + sc->iw - 1, sc->y, 1, sc->ih, 0x00182028);
        }

        //Подпись под иконкой (всегда на подложке - читаемо на любых обоях)
        int32_t tx = sc->x + (sc->iw - sc->lw) / 2;
        if (tx < 2) tx = 2;
        int32_t ty = sc->y + sc->ih + 3;
        ugui_fill_rect(&cnv, tx - 2, ty - 1, sc->lw + 4, 10,
                       (i == sel_sc) ? SC_LABEL_BG_SEL : SC_LABEL_BG);
        ugui_text(&cnv, tx, ty, sc->name, 0x00FFFFFF);
    }
}

//Ярлык под точкой. Габарит - как в draw_shortcuts:
//Иконка плюс подложка подписи, которая может выступать шире иконки
//(клик по видимому краю подписи не должен проваливаться в пустой стол).
//-1 = мимо
static int sc_at(int16_t mx, int16_t my)
{
    for (int i = 0; i < sc_count; i++)
    {
        chorus_shortcut_t *sc = &scs[i];
        int32_t lx = sc->x + (sc->iw - sc->lw) / 2;
        if (lx < 2) lx = 2;
        int32_t sx0 = (sc->x < lx - 2) ? sc->x : lx - 2;
        int32_t sx1 = (sc->x + sc->iw > lx + sc->lw + 2)
                      ? sc->x + sc->iw : lx + sc->lw + 2;
        if (mx >= sx0 && mx < sx1 &&
                my >= sc->y && my < sc->y + sc->ih + 14)
        {
            return i;
        }
    }
    return -1;
}

//--- Окна ---

//Буфер сетки под новый размер консоли (0 = не хватило памяти)
static int win_ensure_cells(chorus_win_t *w, uint32_t cols, uint32_t rows)
{
    uint32_t need = cols * rows;
    if (w->cells_cap >= need && w->cells) return 0;
    wm_cell_t *nb = (wm_cell_t *)malloc(need * sizeof(wm_cell_t));
    if (!nb) return -1;
    if (w->cells) free(w->cells);
    w->cells = nb;
    w->cells_cap = need;
    return 0;
}

//=== Разделяемая сетка терминала ===

//Срез состояния терминала из заголовка (для кадров без изменений сетки):
//курсор/мигание/цвета WM читает напрямую
static void tty_info_from_shdr(const wm_tty_shdr_t *h, wm_tty_info_t *out)
{
    out->state             = 1;
    out->cols              = h->cols;
    out->rows              = h->rows;
    out->cell_w            = h->cell_w;
    out->cell_h            = h->cell_h;
    out->cursor_col        = h->cursor_col;
    out->cursor_row        = h->cursor_row;
    out->cursor_code       = h->cursor_code;
    out->cursor_period     = h->cursor_period;
    out->tick_count        = h->tick_count;
    out->dirty_generation  = h->dirty_generation;
    out->bbox_row          = 0;
    out->bbox_col          = 0;
    out->bbox_rows         = 0;
    out->bbox_cols         = 0;
    out->fgcolor           = h->fgcolor;
    out->bgcolor           = h->bgcolor;
    out->kernel_line_active = h->kernel_line_active;
    out->line_edit_active   = h->line_edit_active;
}

//Левый верх видимой сетки терминала в канвасе (по текущей геометрии окна)
static void term_grid_origin(const chorus_win_t *w, int32_t *gx, int32_t *gy)
{
    int32_t fx = w->x + CH_BODY_LEFT;
    int32_t fy = w->y + CH_BODY_TOP;
    int32_t fw = w->w - CH_BODY_LEFT - CH_BODY_RIGHT;
    int32_t fh = w->h - CH_BODY_TOP - CH_BODY_BOTTOM;
    int32_t gw = (int32_t)(w->view_cols * w->cell_w);
    int32_t gh = (int32_t)(w->view_rows * w->cell_h);
    int32_t ox = fx + (fw - gw) / 2;
    int32_t oy = fy + (fh - gh) / 2;
    if (ox < fx) ox = fx;
    if (oy < fy) oy = fy;
    *gx = ox;
    *gy = oy;
}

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

//Зона ресайза: Правый нижний угол окна (уголок 11x11 внутри рамки)
static bool win_rsz_at(const chorus_win_t *w, int32_t mx, int32_t my)
{
    return (mx >= w->x + w->w - 13 && mx < w->x + w->w - 1 &&
            my >= w->y + w->h - 13 && my < w->y + w->h - 1);
}

//--- GUI-окна (канал клиент -> WM) ---

//Левый верх контента GUI-окна в канвасе (клиентская область PANEL, контент центрируется)
static void gui_face_origin(const chorus_win_t *w, int32_t *gx, int32_t *gy)
{
    int32_t fx = w->x + CH_BODY_LEFT;
    int32_t fy = w->y + CH_BODY_TOP;
    int32_t fw = w->w - CH_BODY_LEFT - CH_BODY_RIGHT;
    int32_t fh = w->h - CH_BODY_TOP - CH_BODY_BOTTOM;
    int32_t gw = (int32_t)w->gui_w;
    int32_t gh = (int32_t)w->gui_h;
    if (gw > fw) gw = fw;
    if (gh > fh) gh = fh;
    int32_t ox = fx + (fw - gw) / 2;
    int32_t oy = fy + (fh - gh) / 2;
    if (ox < fx) ox = fx;
    if (oy < fy) oy = fy;
    *gx = ox;
    *gy = oy;
}

//Событие фокуса GUI-окну (если слот жив).
//Разделяемый канвас: Кольцо заголовка пишем сами
static void gui_push_focus(chorus_win_t *w, int focused)
{
    if (!w->gui || w->win_id == 0) return;
    uint32_t ev = utty_win_ev_focus(focused);
    if (w->sh_va)
    {
        if (utty_sh_alive(w->sh_va, w->gui_w, w->gui_h, w->gui_cpp))
        {
            if (utty_sh_ev_push(w->sh_va, ev)) w->ev_focus = focused;
        }
        else
        {
            w->sh_va = 0;   //Слот мертв/переиспользован - дальше через WIN_QUERY
        }
        return;
    }
    if (utty_win_push_events(w->win_id, &ev, 1) >= 0)
    {
        w->ev_focus = focused;
    }
}

//Фокус клавиатуры и события FOCUS по текущему z-порядку.
//Клавиатура GUI-окна идет в tty его клиента (owner_tty - терминал, из которого
//клиент запущен, шелл этого терминала в этот момент ждет дочерний процесс и кольцо не читает)
static void gui_focus_sync(void)
{
    if (z_count > 0)
    {
        utty_tty_set_focus(wins[z_order[z_count - 1]].tty_id);
    }
    else
    {
        utty_tty_set_focus(0);
    }
    for (int zi = 0; zi < z_count; zi++)
    {
        chorus_win_t *w = &wins[z_order[zi]];
        if (!w->gui) continue;
        int focused = (zi == z_count - 1) ? 1 : 0;
        if (w->ev_focus != focused) gui_push_focus(w, focused);
    }
}

//Забрать свежий контент GUI-окна из слота в Ring 3 буфер (если версия выросла).
//Первое чтение - весь контент, дальше - только прямоугольник повреждения слота
//(ядро WIN_GET кладет регион по тем же координатам, что и в слоте),
//мигание каретки и частичные перерисовки клиента не гоняют весь канвас.
//Разделяемый канвас не копируется вовсе - gui_window_blit читает слот напрямую
static void gui_window_fetch(chorus_win_t *w)
{
    if (w->sh_va) return;
    if (!w->gui_buf || w->gui_w == 0 || w->gui_h == 0) return;
    if (w->gui_have && w->gui_gen_src == w->gui_gen_copied) return;

    if (!w->gui_have || w->gui_dmg_w == 0 || w->gui_dmg_h == 0)
    {
        if (utty_win_get(w->win_id, 0, 0, w->gui_w, w->gui_h,
                         w->gui_w * w->gui_cpp, w->gui_buf) != WM_OK) return;
    }
    else
    {
        uint32_t bx = w->gui_dmg_x, by = w->gui_dmg_y;
        uint32_t bw = w->gui_dmg_w, bh = w->gui_dmg_h;
        if (bx >= w->gui_w || by >= w->gui_h) return;   //мусорный bbox - целиком в следующий раз
        if (bx + bw > w->gui_w) bw = w->gui_w - bx;
        if (by + bh > w->gui_h) bh = w->gui_h - by;
        if (bw == 0 || bh == 0) return;
        if (utty_win_get(w->win_id, bx, by, bw, bh,
                         w->gui_w * w->gui_cpp, w->gui_buf) != WM_OK) return;
    }
    w->gui_gen_copied = w->gui_gen_src;
    w->gui_have = 1;
}

//Контент GUI-окна в канвас:
//Копия строк из Ring 3 буфера или напрямую из разделяемого слота
static void gui_window_blit(chorus_win_t *w,
                            int32_t bx0, int32_t by0, int32_t bx1, int32_t by1)
{
    if (!w->sh_va && (!w->gui_buf || w->gui_w == 0 || w->gui_h == 0)) return;
    if (w->sh_va && !utty_sh_alive(w->sh_va, w->gui_w, w->gui_h, w->gui_cpp)) return;

    const uint8_t *src = w->sh_va ? utty_sh_canvas(w->sh_va) : w->gui_buf;

    int32_t fw = w->w - CH_BODY_LEFT - CH_BODY_RIGHT;
    int32_t fh = w->h - CH_BODY_TOP - CH_BODY_BOTTOM;
    if (fw <= 0 || fh <= 0) return;

    int32_t gw = (int32_t)w->gui_w;
    int32_t gh = (int32_t)w->gui_h;
    if (gw > fw) gw = fw;
    if (gh > fh) gh = fh;

    int32_t gx, gy;
    gui_face_origin(w, &gx, &gy);

    //Пересечение региона с контентом
    int32_t x0 = (bx0 > gx) ? bx0 : gx;
    int32_t y0 = (by0 > gy) ? by0 : gy;
    int32_t x1 = (bx1 < gx + gw - 1) ? bx1 : gx + gw - 1;
    int32_t y1 = (by1 < gy + gh - 1) ? by1 : gy + gh - 1;
    if (x0 > x1 || y0 > y1) return;

    uint32_t src_pitch = w->gui_w * w->gui_cpp;
    size_t off = (size_t)(x0 - gx) * w->gui_cpp;
    size_t rowbytes = (size_t)(x1 - x0 + 1) * w->gui_cpp;
    for (int32_t yy = y0; yy <= y1; yy++)
    {
        const uint8_t *s = src + (size_t)(yy - gy) * src_pitch + off;
        uint8_t *d = cnv.pix + ((size_t)yy * cnv.w + x0) * cnv.cpp;
        memcpy(d, s, rowbytes);
    }
}

//Индекс chorus-окна по GUI-слоту (или -1)
static int win_by_gui_id(uint32_t win_id)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        if (wins[i].used && wins[i].gui && wins[i].win_id == win_id) return i;
    }
    return -1;
}

//Открыть окно по GUI-слоту клиента (найден в gui_scan).
//Геометрия = контент + декор, заголовок/рамку/кнопки рисует chorus, клиент - клиентскую область
static int open_gui_window(const wm_win_info_arg_t *wi)
{
    int idx = -1;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        if (!wins[i].used) { idx = i; break; }
    }
    if (idx < 0) return -1;   //нет места: слот продолжит жить без окна

    chorus_win_t *w = &wins[idx];
    memset(w, 0, sizeof(*w));
    w->used   = 1;
    w->gui    = 1;
    w->win_id = wi->win_id;
    w->pid    = wi->owner_pid;
    w->tty_id = wi->owner_tty;          //фокус клавиатуры -> tty клиента

    for (int i = 0; wi->title[i] != '\0' && i < 31; i++) w->name[i] = wi->title[i];
    w->name[31] = '\0';

    w->gui_w = wi->w;
    w->gui_h = wi->h;
    w->gui_cpp = wi->cpp ? wi->cpp : 2;
    w->sh_va = wi->sh_va;   //0 = ядерный буфер (старое ядро/фолбэк) - путь WIN_GET
    w->gui_buf = NULL;
    if (!w->sh_va && w->gui_w && w->gui_h)
    {
        w->gui_buf = (uint8_t *)malloc(w->gui_w * w->gui_h * w->gui_cpp);
    }
    w->gui_gen_src = wi->dirty_generation;
    w->gui_gen_copied = 0;
    w->gui_have = 0;
    w->gui_dmg_x = 0;
    w->gui_dmg_y = 0;
    w->gui_dmg_w = 0;
    w->gui_dmg_h = 0;
    w->ev_mx = 0;
    w->ev_my = 0;
    w->ev_btn = 0xFFFFFFFFu;
    w->ev_focus = -1;
    w->btn_hover = -1;
    w->btn_press = -1;   //без этого кнопка close рисуется нажатой (0 = индекс кнопки!)

    //Размер окна: Контент + декор. Экран обрезает изображение (контент может обрезаться)
    int32_t ww = (int32_t)w->gui_w + CH_BODY_LEFT + CH_BODY_RIGHT;
    int32_t wh = (int32_t)w->gui_h + CH_BODY_TOP + CH_BODY_BOTTOM;
    if (ww > (int32_t)scr_w) ww = (int32_t)scr_w;
    if (wh > (int32_t)scr_h) wh = (int32_t)scr_h;

    //Каскад позиций (свое окно в подсчете не участвует - used уже выставлен)
    int used = 0;
    for (int k = 0; k < WM_MAX_WINDOWS; k++)
    {
        if (wins[k].used && k != idx) used++;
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

    z_order[z_count++] = idx;
    gui_focus_sync();
    dmg_all();
    return idx;
}

//Открыть окно: Слот tty (консоль cols x rows), спавн программы, геометрия.
//sc = NULL - терминал по умолчанию (cfg_shell, вся сетка).
//sc->gui - GUI-приложение:
//Окно терминала не создается (процесс спавнится в скрытый слот, окно откроет gui_scan,
//когда клиент объявит GUI-слот)
static int open_window(chorus_shortcut_t *sc)
{
    const char *exec = (sc && sc->exec[0] != '\0') ? sc->exec : cfg_shell;
    uint32_t cols = sc ? sc->cols : 0;
    uint32_t rows = sc ? sc->rows : 0;

    if (sc && sc->gui)
    {
        //GUI-ярлык: Слот tty без окна, спавн, процесс в таблицу скрытых.
        //Слот закроется в главном цикле, когда процесс умрет
        int slot = utty_tty_open_sized(WM_TTY_AUTO, cols, rows);
        if (slot < 0)
        {
            ch_dbg("open(gui): no tty slot\n");
            return -1;
        }

        int pid = utty_tty_spawn((uint32_t)slot, exec, NULL);
        if (pid < 0)
        {
            ch_dbg("open(gui): spawn failed\n");
            utty_tty_close((uint32_t)slot);
            return -1;
        }

        int bp = -1;
        for (int i = 0; i < SHORTCUTS_MAX; i++)
        {
            if (!bgprocs[i].used) { bp = i; break; }
        }
        if (bp < 0)
        {
            ch_dbg("open(gui): bgprocs full\n");
            uproc_killtree((uint32_t)pid);
            utty_tty_close((uint32_t)slot);
            return -1;
        }
        bgprocs[bp].used = 1;
        bgprocs[bp].pid  = (uint32_t)pid;
        bgprocs[bp].slot = (uint32_t)slot;
        bgprocs[bp].miss = 0;
        {
            char b[96]; int p = 0;
            strcpy(b, "win open(gui) slot="); p = 19;
            uitoa((unsigned int)slot, b + p, 10); p += strlen(b + p);
            strcpy(b + p, " pid="); p += 5;
            uitoa((unsigned int)pid, b + p, 10); p += strlen(b + p);
            b[p++] = '\n'; b[p] = 0;
            ch_dbg(b);
        }
        return 0;
    }

    int slot = utty_tty_open_sized(WM_TTY_AUTO, cols, rows);
    if (slot < 0)
    {
        ch_dbg("open: no tty slot\n");
        return -1;
    }

    int idx = win_by_slot((uint32_t)slot);
    if (idx < 0)
    {
        ch_dbg("open: no window slot\n");
        utty_tty_close((uint32_t)slot);
        return -1;
    }

    int pid = utty_tty_spawn((uint32_t)slot, exec, NULL);
    if (pid < 0)
    {
        ch_dbg("open: spawn failed\n");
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
        //Разделяемая сетка: ячейки/курсор/версия - из памяти слота.
        //Если 0 (старое ядро, слот 0, не хватило страниц) - тракт через syscalls
        w->tty_sh_va = info.sh_va;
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

    //Размер окна: Сетка + декор. Экран обрезает изображение (сетка может обрезаться)
    int32_t ww = (int32_t)(w->view_cols * w->cell_w) + CH_BODY_LEFT + CH_BODY_RIGHT;
    int32_t wh = (int32_t)(w->view_rows * w->cell_h) + CH_BODY_TOP + CH_BODY_BOTTOM;
    if (ww > (int32_t)scr_w) ww = (int32_t)scr_w;
    if (wh > (int32_t)scr_h) wh = (int32_t)scr_h;

    //Каскад позиций (свое окно в подсчете не участвует - used уже выставлен)
    int used = 0;
    for (int k = 0; k < WM_MAX_WINDOWS; k++)
    {
        if (wins[k].used && k != idx) used++;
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
    gui_focus_sync();
    dmg_all();
    {
        //Диагностика: пара к "win close" - видно, сколько окон реально открывается и как быстро закрывается
        char b[96]; int p = 0;
        strcpy(b, "win open #"); p = 10;
        uitoa((unsigned int)idx, b + p, 10); p += strlen(b + p);
        strcpy(b + p, " slot="); p += 6;
        uitoa((unsigned int)slot, b + p, 10); p += strlen(b + p);
        strcpy(b + p, " pid="); p += 5;
        uitoa((unsigned int)pid, b + p, 10); p += strlen(b + p);
        strcpy(b + p, " z="); p += 3;
        uitoa((unsigned int)z_count, b + p, 10); p += strlen(b + p);
        b[p++] = '\n'; b[p] = 0;
        ch_dbg(b);
    }
    return idx;
}

//why - источник закрытия для отладочного лога (кнопка close, F3,
//смерть процесса по скану, исчезновение GUI-слота)
static void close_window(int idx, const char *why)
{
    if (idx < 0 || idx >= WM_MAX_WINDOWS || !wins[idx].used) return;
    chorus_win_t *w = &wins[idx];

    {
        char b[128]; int p = 0;
        strcpy(b, "win close #"); p = 11;
        uitoa((unsigned int)idx, b + p, 10); p += strlen(b + p);
        strcpy(b + p, " why="); p += 5;
        if (why) { while (*why && p < 100) b[p++] = *why++; }
        strcpy(b + p, " pid="); p += 5;
        uitoa(w->pid, b + p, 10); p += strlen(b + p);
        b[p++] = '\n'; b[p] = 0;
        ch_dbg(b);
    }

    dmg_all();   //Дырка от окна: Под ним чужие пиксели

    if (w->gui)
    {
        //Клиент GUI-окна: Убиваем только его дерево. Терминальный слот не наш
        //(принадлежит окну терминала, из которого клиент запущен) - не трогаем
        uproc_killtree(w->pid);
    }
    else
    {
        uproc_killtree(w->pid);
        utty_tty_close(w->tty_id);
    }

    if (w->gui_buf)
    {
        free(w->gui_buf);
        w->gui_buf = NULL;
    }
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
    if (rsz_win == idx) rsz_win = -1;
    //Контур исчез вместе с окном - накопленная геометрия больше не нужна
    rub_drag_have = 0;
    rub_rsz_have = 0;
    if (grip_hover == idx) grip_hover = -1;
    if (gui_grab == idx) gui_grab = -1;
    if (press_win == idx)
    {
        press_win = -1;
        press_btn = -1;
    }

    //Фокус новому верхнему окну (или системной консоли) + события FOCUS
    gui_focus_sync();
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
        gui_focus_sync();
        return;
    }


    int old_top = z_order[z_count - 1];
    dmg_rect(wins[old_top].x, wins[old_top].y, wins[old_top].w, wins[old_top].h);

    for (int k = zi; k < z_count - 1; k++) z_order[k] = z_order[k + 1];
    z_order[z_count - 1] = idx;

    dmg_rect(wins[idx].x, wins[idx].y, wins[idx].w, wins[idx].h);
    gui_focus_sync();
}

//Фокус по кругу: Нижнее окно наверх
static void cycle_focus(void)
{
    if (z_count < 2) return;
    int bottom = z_order[0];
    for (int k = 0; k < z_count - 1; k++) z_order[k] = z_order[k + 1];
    z_order[z_count - 1] = bottom;
    gui_focus_sync();
    dmg_all();
}

//Развернуть/восстановить окно. Контент обязан следовать за рамкой:
//Терминал - ресайз видимой сетки (WM_OP_TTY_RESIZE),
//GUI-окно - ресайз контента слота (WM_OP_WIN_RESIZE, клиент узнает и перерисует канвас)
static void toggle_max(int idx)
{
    chorus_win_t *w = &wins[idx];
    if (grip_hover == idx) grip_hover = -1;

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

        if (w->gui)
        {
            //Контент = вся клиентская область окна (в пределах лимита пикселей слота),
            //при отказе контент останется прежним - центрируется в клиентской области
            int32_t cw = (int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT;
            int32_t chh = (int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM;
            if (cw > 0 && chh > 0 &&
                    (int64_t)cw * (int64_t)chh > (int64_t)WM_GUI_MAX_PIX)
            {
                chh = (int32_t)(WM_GUI_MAX_PIX / (uint32_t)cw);
            }
            if (cw > 0 && chh > 0 &&
                    ((uint32_t)cw != w->gui_w || (uint32_t)chh != w->gui_h))
            {
                ch_dbg("max: win resize\n");
                utty_win_resize(w->win_id, (uint32_t)cw, (uint32_t)chh);
                //gui_w/gui_h/gui_buf обновит gui_scan по следующему WIN_QUERY
            }
        }
        else
        {
            //Сетка на всю клиентскую область окна (целые знакоместа), видимый размер меняет ядро
            uint32_t cw_ = w->cell_w ? w->cell_w : 8;
            uint32_t ch_ = w->cell_h ? w->cell_h : 8;
            int32_t cols = ((int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT) / (int32_t)cw_;
            int32_t rows = ((int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM) / (int32_t)ch_;
            if (cols < 4) cols = 4;
            if (rows < 2) rows = 2;
            if (cols > (int32_t)CH_CONSOLE_COLS) cols = (int32_t)CH_CONSOLE_COLS;
            if (rows > (int32_t)CH_CONSOLE_ROWS) rows = (int32_t)CH_CONSOLE_ROWS;
            if (cols != (int32_t)w->view_cols || rows != (int32_t)w->view_rows)
            {
                ch_dbg("max: tty resize\n");
                if (utty_tty_resize(w->tty_id, (uint32_t)cols, (uint32_t)rows) == WM_OK)
                {
                    win_ensure_cells(w, (uint32_t)cols, (uint32_t)rows);
                    w->view_cols = (uint32_t)cols;
                    w->view_rows = (uint32_t)rows;
                }
            }
        }
    }
    else
    {
        w->x = w->rest_x;
        w->y = w->rest_y;
        w->w = w->rest_w;
        w->h = w->rest_h;

        if (w->gui)
        {
            //Контент обратно под размер клиентской области
            int32_t cw = w->rest_w - CH_BODY_LEFT - CH_BODY_RIGHT;
            int32_t chh = w->rest_h - CH_BODY_TOP - CH_BODY_BOTTOM;
            if (cw < CH_GUI_MIN_W) cw = CH_GUI_MIN_W;
            if (chh < CH_GUI_MIN_H) chh = CH_GUI_MIN_H;
            if (cw > 0 && chh > 0 &&
                    ((uint32_t)cw != w->gui_w || (uint32_t)chh != w->gui_h))
            {
                ch_dbg("restore: win resize\n");
                utty_win_resize(w->win_id, (uint32_t)cw, (uint32_t)chh);
            }
        }
        else
        {
            //Сетка обратно под прежний размер окна, окно - точно под сетку
            uint32_t cw_ = w->cell_w ? w->cell_w : 8;
            uint32_t ch_ = w->cell_h ? w->cell_h : 8;
            int32_t cols = (w->rest_w - CH_BODY_LEFT - CH_BODY_RIGHT) / (int32_t)cw_;
            int32_t rows = (w->rest_h - CH_BODY_TOP - CH_BODY_BOTTOM) / (int32_t)ch_;
            if (cols < 4) cols = 4;
            if (rows < 2) rows = 2;
            if (cols > (int32_t)CH_CONSOLE_COLS) cols = (int32_t)CH_CONSOLE_COLS;
            if (rows > (int32_t)CH_CONSOLE_ROWS) rows = (int32_t)CH_CONSOLE_ROWS;
            if (cols != (int32_t)w->view_cols || rows != (int32_t)w->view_rows)
            {
                ch_dbg("restore: tty resize\n");
                if (utty_tty_resize(w->tty_id, (uint32_t)cols, (uint32_t)rows) == WM_OK)
                {
                    win_ensure_cells(w, (uint32_t)cols, (uint32_t)rows);
                    w->view_cols = (uint32_t)cols;
                    w->view_rows = (uint32_t)rows;
                }
            }
            w->w = (int32_t)(w->view_cols * cw_) + CH_BODY_LEFT + CH_BODY_RIGHT;
            w->h = (int32_t)(w->view_rows * ch_) + CH_BODY_TOP + CH_BODY_BOTTOM;
        }

        if (w->x < 0) w->x = 0;
        if (w->y < 0) w->y = 0;
        if (w->x + w->w > (int32_t)scr_w) w->x = (int32_t)scr_w - w->w;
        if (w->y + w->h > (int32_t)scr_h) w->y = (int32_t)scr_h - w->h;
        if (w->x < 0) w->x = 0;
        if (w->y < 0) w->y = 0;
        w->maximized = 0;
    }
    dmg_all();
}

//Скан GUI-слотов клиентов (канал клиент -> WM):
//Есть ли открытые legacy-слоты (канвас в ядерном буфере):
//Их контент виден только через WIN_SCAN/WIN_GET - таким слотам нужен путь через системный вызов
static int state_sh_legacy_open(void)
{
    if (!state_sh) return 1;
    for (uint32_t i = 0; i < WM_GUI_MAX; i++)
    {
        if (state_sh->state[i] && !state_sh->shared[i]) return 1;
    }
    return 0;
}

//Быстрый путь разделяемой сводки (WM_OP_STATE_MAP):
//Структурных изменений не было, все открытые слоты - разделяемые.
//Версию и bbox контента читаем прямо из заголовков канвасов
//(они замаплены в каталог chorus при WIN_OPEN),
//bbox гасим сами - это делал WIN_SCAN(reset_bbox)
static void gui_scan_shared_content(void)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        chorus_win_t *gw = &wins[i];
        if (!gw->used || !gw->gui || !gw->sh_va) continue;
        volatile wm_gui_shdr_t *sh = (volatile wm_gui_shdr_t *)gw->sh_va;
        if (sh->magic != WM_GUI_SH_MAGIC) continue;
        //Seqlock: версия -> bbox -> версия. Срез порван (клиент писал) -
        //окно перечитается следующим проходом
        uint32_t gen = sh->dirty_generation;
        if (gen == gw->gui_gen_src) continue;
        uint32_t bx = sh->bbox_x, by = sh->bbox_y;
        uint32_t bw = sh->bbox_w, bh = sh->bbox_h;
        if (sh->dirty_generation != gen) continue;
        gw->gui_gen_src = gen;
        gw->gui_dmg_x = bx;
        gw->gui_dmg_y = by;
        gw->gui_dmg_w = bw;
        gw->gui_dmg_h = bh;
        if (bw && bh)
        {
            int32_t fx, fy;
            gui_face_origin(gw, &fx, &fy);
            dmg_rect(fx + (int32_t)bx, fy + (int32_t)by,
                     (int32_t)bw, (int32_t)bh);
        }
        else
        {
            dmg_rect(gw->x, gw->y, gw->w, gw->h);   //bbox пуст - все окно
        }
        //Гасим bbox слота сами (WIN_SCAN reset_bbox делал то же ядром).
        //Клиент пишет пиксели -> bbox -> версию:
        //Обнуление либо успеет до его записи bbox (union покроет регион),
        //либо между bbox и версией (следующая версия придет с пустым bbox -
        //перерисуем все окно, это безопасно)
        sh->bbox_w = 0;
        sh->bbox_h = 0;
    }
}

//Новые слоты открываются окнами, исчезнувшие (клиент умер) закрываются.
//Сводка всех слотов берется одним вызовом utty_win_scan (WM_OP_WIN_SCAN)
//reset_bbox=1: WM потребляет прямоугольники повреждения слотов - в зону
//перерисовки идет только он (клиент под WM кладет только изменившиеся регионы).
//Новый слот разбирается отдельным WIN_QUERY.
//С разделяемой сводкой (WM_OP_STATE_MAP) WIN_SCAN зовется только при смене
//версии снимка или при наличии открытых legacy-слотов
static void gui_scan(void)
{
    //Разделяемая сводка слотов (WM_OP_STATE_MAP)
    //Версия снимка не менялась и открытых legacy-слотов (ядерный буфер) нет -
    //структурных изменений быть не может, контент читаем прямо из заголовков канвасов
    if (state_sh && state_sh->generation == state_sh_gen &&
            !state_sh_legacy_open())
    {
        gui_scan_shared_content();
        return;
    }
    //Срез поколения до системного вызова:
    //Изменение множества слотов в момент скана не потеряется
    uint32_t gen_before = state_sh ? state_sh->generation : 0;
    wm_win_scan_arg_t scan;
    if (utty_win_scan(1, &scan) != WM_OK) return;
    if (state_sh) state_sh_gen = gen_before;

    for (uint32_t i = 0; i < WM_GUI_MAX; i++)
    {
        const wm_win_scan_rec_t *rec = &scan.win[i];
        uint32_t id = i + 1;

        int idx = win_by_gui_id(id);
        if (!rec->state)
        {
            if (idx >= 0) close_window(idx, "gui-scan");   //клиент умер - окно закрывается
            continue;
        }
        if (idx >= 0)
        {
            chorus_win_t *gw = &wins[idx];

            //Размер/формат контента изменился (WIN_RESIZE): Перезалить буфер.
            //Разделяемый канвас не копируется - достаточно обновить геометрию
            if (gw->gui_w != rec->w || gw->gui_h != rec->h ||
                    (rec->cpp && gw->gui_cpp != rec->cpp))
            {
                gw->gui_w = rec->w;
                gw->gui_h = rec->h;
                if (rec->cpp) gw->gui_cpp = rec->cpp;
                if (gw->gui_buf)
                {
                    free(gw->gui_buf);
                    gw->gui_buf = NULL;
                }
                if (!gw->sh_va && gw->gui_w && gw->gui_h)
                {
                    gw->gui_buf = (uint8_t *)malloc(gw->gui_w * gw->gui_h * gw->gui_cpp);
                }
                gw->gui_have = 0;
                gw->gui_gen_copied = 0;
                dmg_rect(gw->x, gw->y, gw->w, gw->h);
            }

            //Новый контент (версия выросла при WIN_PUT/WIN_RESIZE клиента):
            //В зону идет прямоугольник повреждения слота в координатах окна
            if (gw->gui_gen_src != rec->dirty_generation)
            {
                gw->gui_gen_src = rec->dirty_generation;
                gw->gui_dmg_x = rec->bbox_x;
                gw->gui_dmg_y = rec->bbox_y;
                gw->gui_dmg_w = rec->bbox_w;
                gw->gui_dmg_h = rec->bbox_h;
                if (rec->bbox_w && rec->bbox_h)
                {
                    int32_t fx, fy;
                    gui_face_origin(gw, &fx, &fy);
                    dmg_rect(fx + (int32_t)rec->bbox_x, fy + (int32_t)rec->bbox_y,
                             (int32_t)rec->bbox_w, (int32_t)rec->bbox_h);
                }
                else
                {
                    dmg_rect(gw->x, gw->y, gw->w, gw->h);   //bbox пуст - все окно
                }
            }
            continue;
        }

        //Новый слот: Заголовок/владелец берутся отдельным WIN_QUERY
        //и только один раз - при открытии окна
        wm_win_info_arg_t wi;
        if (utty_win_query(id, 1, &wi) != WM_OK || !wi.state) continue;
        open_gui_window(&wi);
    }
}

//--- Отрисовка окна ---

//Перерисовать кнопку заголовка в состоянии state (UGUI_STATE_*)
static void draw_winbtn(chorus_win_t *w, int which, int state)
{
    const ugui_rect_t *r = (which == 0) ? &w->btn_close : &w->btn_max;
    int ax = (which == 0) ? 0 : 28;   //close/max в атласе
    if (r->w <= 0) return;
    ugui_tile(&cnv, &atlas, ax, 38 + 14 * state, CH_WBTN_SIZE, CH_WBTN_SIZE, r->x, r->y);
}

//Угол ресайза: Диагональные штрихи в правом нижнем углу тела окна
//(перпендикулярны диагонали угла, как в классических WM).
//Для терминалов перекрывает угол последней ячейки - рамка WM важнее
static void draw_grip(const chorus_win_t *w, int hover)
{
    if (w->maximized) return;   //развернутому окну уголок не нужен
    int32_t x0 = w->x + w->w - 12;   //зона уголка 10x10 внутри рамки
    int32_t y0 = w->y + w->h - 12;
    uint32_t c_dark  = hover ? 0x00245878 : 0x002A2E34;   //тень штриха
    uint32_t c_light = hover ? 0x006898B8 : 0x00ECECEC;   //светлая грань
    for (int32_t yy = 0; yy < 10; yy++)
    {
        for (int32_t xx = 0; xx < 10; xx++)
        {
            //штрихи "/" (глиф отразили по горизонтали: была "\\"):
            //сумма (x-x0)+(y-y0) постоянна вдоль штриха
            int32_t d = xx + yy;
            if (d < 9 || d > 15 || (d % 3) != 0) continue;
            ugui_fill_rect(&cnv, x0 + xx, y0 + yy, 1, 1, c_dark);
            if (yy > 0)
            {
                ugui_fill_rect(&cnv, x0 + xx, y0 + yy - 1, 1, 1, c_light);
            }
        }
    }
}

//Перерисовать окно в пределах региона перерисовки [bx0..bx1]x[by0..by1]:
//Декор рисует ugui (пиксели ограничены клипом, циклы ugui считают по клипу),
//сетка терминала и контент GUI-окна перерисовываются только в строках региона -
//мигание курсора развернутого терминала не должно перерисовывать все окно
static void draw_window(chorus_win_t *w, int is_top,
                        int32_t bx0, int32_t by0, int32_t bx1, int32_t by1)
{
    //Декор: Рамка + заголовок + кнопки + тело PANEL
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

    //Уголок ресайза: Рисуется, только если регион задевает его угол
    int32_t grx = w->x + w->w - 12;
    int32_t gry = w->y + w->h - 12;
    int grip_hit = (!w->maximized &&
                    bx0 <= grx + 9 && grx <= bx1 &&
                    by0 <= gry + 9 && gry <= by1);

    //GUI-окно: Декор рисует chorus, клиентскую область - клиент (канал клиент -> WM).
    //Контент забирается из слота при росте версии (весь или bbox)
    if (w->gui)
    {
        gui_window_fetch(w);
        gui_window_blit(w, bx0, by0, bx1, by1);
        if (grip_hit)
        {
            draw_grip(w, (rsz_win == (int)(w - wins)) ||
                      (grip_hover == (int)(w - wins)));
        }
        return;
    }

    //Сетка терминала
    uint32_t cols = w->view_cols;
    uint32_t rows = w->view_rows;
    if (cols == 0 || rows == 0) return;
    //Разделяемая сетка (фаза C) читается напрямую - Ring 3 буфер не нужен
    if (!w->tty_sh_va && (!w->cells || w->cells_cap < cols * rows)) return;

    //Геометрия сетки (левый верх клиентской области + центрирование) - запоминаем для курсора
    int32_t gx, gy;
    term_grid_origin(w, &gx, &gy);
    w->grid_x = gx;
    w->grid_y = gy;

    int32_t gw = (int32_t)(cols * w->cell_w);

    //Строки сетки, попадающие в регион (сетка может быть вне региона вовсе)
    int32_t r0 = (by0 - gy) / (int32_t)w->cell_h;
    int32_t r1 = (by1 - gy) / (int32_t)w->cell_h;
    if (r0 < 0) r0 = 0;
    if (r1 >= (int32_t)rows) r1 = (int32_t)rows - 1;
    if (r0 > r1)
    {
        if (grip_hit)
        {
            draw_grip(w, (rsz_win == (int)(w - wins)) ||
                      (grip_hover == (int)(w - wins)));
        }
        return;
    }

    //Фон терминала под прозрачными ячейками: только строки региона
    ugui_fill_rect(&cnv, gx, gy + r0 * (int32_t)w->cell_h, gw,
                   (r1 - r0 + 1) * (int32_t)w->cell_h, cfg_term_bg);

    //Свежие ячейки региона: разделяемая сетка - строки читаются
    //из окна слота напрямую (0 копирования), иначе - одним вызовом
    //TTY_GET_CELLS (строки r0..r1, столбцы все)
    uint32_t nr = (uint32_t)(r1 - r0 + 1);
    const wm_cell_t *sh_rows = NULL;
    uint32_t sh_stride = 0;
    const wm_tty_shdr_t *sh = utty_tty_shdr(w->tty_sh_va);
    if (sh)
    {
        sh_rows  = utty_tty_sh_cells(w->tty_sh_va);
        sh_stride = sh->stride;
    }
    else if (utty_tty_get_cells(w->tty_id, (uint32_t)r0, 0, nr, cols,
                                w->cells, w->cells_cap) < 0) return;

    //Ячейки: пробеги с одинаковой парой (bg, color) - заливка + строка глифов
    char txt[4 * 128 + 1];
    for (uint32_t ri = 0; ri < nr; ri++)
    {
        const wm_cell_t *row = sh_rows
                ? sh_rows + (size_t)(r0 + ri) * sh_stride
                : w->cells + (size_t)ri * cols;
        int32_t y = gy + (int32_t)((r0 + ri) * w->cell_h);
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

    //Текстовый курсор верхнего окна (мигающий блок) только если его строка попала в регион
    //(иначе перерисовывать его не просили)
    if (is_top && cur_shown && cur_win == (int)(w - wins) && cur_row < rows)
    {
        int32_t cr = (int32_t)cur_row;
        if (cr >= r0 && cr <= r1)
        {
            int32_t cx = gx + (int32_t)(cur_col * w->cell_w);
            int32_t cy = gy + cr * (int32_t)w->cell_h;
            ugui_fill_rect(&cnv, cx, cy, (int32_t)w->cell_w, (int32_t)w->cell_h, cur_color);
            cur_rx = cx;
            cur_ry = cy;
            cur_rw = (int32_t)w->cell_w;
            cur_rh = (int32_t)w->cell_h;
        }
    }

    if (grip_hit)
    {
        draw_grip(w, (rsz_win == (int)(w - wins)) ||
                  (grip_hover == (int)(w - wins)));
    }
}

//--- Композинг ---

//Перерисовать прямоугольник канваса [x0..x1]x[y0..y1] и выложить его на экран.
//Курсор, если попадает в прямоугольник, расширяет его до своих полных границ
static void composite_region(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= (int32_t)scr_w) x1 = (int32_t)scr_w - 1;
    if (y1 >= (int32_t)scr_h) y1 = (int32_t)scr_h - 1;
    if (x0 > x1 || y0 > y1) return;

    //Контур под перерисовкой:
    //XOR-пиксели убираем до перекраски региона, иначе перерисовка запишет
    //обычный фон поверх инвертированных пикселей.
    //rubber_update в конце фазы перерисовки покажет контур заново
    if (rubber_hits(x0, y0, x1, y1)) rubber_hide();

    int paint_cursor = 0;
    if (have_mouse)
    {
        int32_t rx, ry, rw, rh;
        ugui_cursor_screen_rect(mouse_x, mouse_y, cur_cursor,
                                &rx, &ry, &rw, &rh, &cnv);
        int32_t cx1 = rx + rw - 1;
        int32_t cy1 = ry + rh - 1;
        if (rx <= x1 && x0 <= cx1 && ry <= y1 && y0 <= cy1)
        {
            if (rx < x0) x0 = rx;
            if (ry < y0) y0 = ry;
            if (cx1 > x1) x1 = cx1;
            if (cy1 > y1) y1 = cy1;
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 >= (int32_t)scr_w) x1 = (int32_t)scr_w - 1;
            if (y1 >= (int32_t)scr_h) y1 = (int32_t)scr_h - 1;
            paint_cursor = 1;
        }
    }

    ugui_set_clip(&cnv, x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    wp_rect(x0, y0, x1, y1);
    draw_shortcuts(x0, y0, x1, y1);

    for (int zi = 0; zi < z_count; zi++)
    {
        chorus_win_t *w = &wins[z_order[zi]];
        if (w->x > x1 || w->x + w->w <= x0 ||
                w->y > y1 || w->y + w->h <= y0) continue;   //Окно вне региона
        draw_window(w, zi == z_count - 1, x0, y0, x1, y1);
    }
    ugui_reset_clip(&cnv);

    if (paint_cursor)
    {
        ugui_cursor_paint(&cnv, &cursors, cur_cursor, mouse_x, mouse_y);
    }

    ch_screen_blit(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

//--- Ввод: мышь ---

static void handle_press(int16_t mx, int16_t my, int force_double, uint32_t ptick)
{
    {
        char b[96]; int p = 0;
        strcpy(b, "press "); p = 6;
        uitoa((unsigned int)mx, b + p, 10); p += strlen(b + p);
        b[p++] = ',';
        uitoa((unsigned int)my, b + p, 10); p += strlen(b + p);
        b[p++] = '\n'; b[p] = 0;
        ch_dbg(b);
    }

    //1) Окна сверху вниз
    for (int zi = z_count - 1; zi >= 0; zi--)
    {
        int idx = z_order[zi];
        chorus_win_t *w = &wins[idx];
        if (mx >= w->x && mx < w->x + w->w && my >= w->y && my < w->y + w->h)
        {
            if (zi != z_count - 1) raise_window(idx);

            //Уголок ресайза (правый нижний угол): Захват перетаскивания размера
            if (!w->maximized && win_rsz_at(w, mx, my))
            {
                rsz_win = idx;
                rsz_dx = (int32_t)mx - (w->x + w->w);   //Смещение курсора от края
                rsz_dy = (int32_t)my - (w->y + w->h);
                grip_hover = idx;
                rub_rsz_have = 0;   //Без этого отпускание без движения применит чужой размер
                return;
            }

            //Нажатие в GUI-окне: Захват доставки событий мыши
            //(клиент получает координаты контента, пока кнопка удерживается)
            if (w->gui) gui_grab = idx;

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
                //Заголовок: Перетаскивание
                drag_win = idx;
                drag_ox = (int32_t)mx - w->x;
                drag_oy = (int32_t)my - w->y;
                rub_drag_have = 0;   //Без этого отпускание без движения применит чужую позицию
            }
            return;
        }
    }

    //2) Ярлыки рабочего стола.
    //Попадание проверяем сначала по видимой позиции курсора
    int si = sc_at(mouse_x, mouse_y);
    if (si < 0) si = sc_at(mx, my);
    {
        char b[96]; int p = 0;
        strcpy(b, "sc_at="); p = 6;
        uitoa((unsigned int)si, b + p, 10); p += strlen(b + p);
        b[p++] = '\n'; b[p] = 0;
        ch_dbg(b);
    }
    if (si >= 0)
    {
        //Двойной клик:
        //Тот же ярлык в окне времени от тика нажатия.
        int is_double = (force_double ||
                         (si == last_press_sc &&
                          ptick - last_press_ticks <= cfg_dbl_ticks));

        //Диагностика решения (debug_log=1 -> /chorus.log):
        //dt - тики между нажатиями, dx/dy - разброс позиций нажатий,
        //f - нажатия пачкой (force), D - признан двойным
        {
            char b[128]; int p = 0;
            int adx = (int)mx - (int)last_press_x; if (adx < 0) adx = -adx;
            int ady = (int)my - (int)last_press_y; if (ady < 0) ady = -ady;
            strcpy(b, "dbl si="); p = 7;
            uitoa((unsigned int)si, b + p, 10); p += strlen(b + p);
            strcpy(b + p, " pt="); p += 4;
            uitoa(ptick, b + p, 10); p += strlen(b + p);
            strcpy(b + p, " dt="); p += 4;
            uitoa(ptick - last_press_ticks, b + p, 10); p += strlen(b + p);
            strcpy(b + p, " dx="); p += 4;
            uitoa((unsigned int)adx, b + p, 10); p += strlen(b + p);
            strcpy(b + p, " dy="); p += 4;
            uitoa((unsigned int)ady, b + p, 10); p += strlen(b + p);
            strcpy(b + p, " f="); p += 3;
            b[p++] = force_double ? '1' : '0';
            b[p++] = is_double ? 'D' : '-';
            b[p++] = '\n'; b[p] = 0;
            ch_dbg(b);
        }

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
        last_press_ticks = ptick;
        last_press_x = mx;
        last_press_y = my;

        if (is_double)
        {
            if (open_window(&scs[si]) < 0)
            {
                //Запуск не удался (нет слота tty/окна, спавн отклонен).
                ch_dbg("dbl: open_window failed\n");
            }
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

//Удержание кнопки: Визуальное нажатие кнопки заголовка только внутри нее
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
        //Сброс визуального нажатия до действия:
        //Без него кнопка max после клика остается нарисованной нажатой
        //(toggle_max перерисовывает все окно, но btn_press у него не сбрасывает)
        w->btn_press = -1;
        w->btn_hover = bn;
        if (btn == 0) close_window(idx, "btn-close");
        else          toggle_max(idx);
        return;
    }

    //Отпустили мимо кнопки: Сброс визуального нажатия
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
    if (drag_win >= 0 || rsz_win >= 0 || z_count == 0) return;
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

    //Подсветка уголка верхнего окна
    int gh = (!w->maximized && win_rsz_at(w, mouse_x, mouse_y)) ? idx : -1;
    if (gh != grip_hover)
    {
        if (grip_hover >= 0 && wins[grip_hover].used)
        {
            chorus_win_t *gw = &wins[grip_hover];
            dmg_rect(gw->x + gw->w - 12, gw->y + gw->h - 12, 10, 10);
        }
        grip_hover = gh;
        if (gh >= 0)
        {
            dmg_rect(w->x + w->w - 12, w->y + w->h - 12, 10, 10);
        }
    }
}

//Доставка событий мыши GUI-окнам: Координаты контента + кнопки.
//Цель - окно захвата (там началось удержание кнопки, события идут, пока курсор вне окна),
//иначе верхнее GUI-окно под курсором.
//Событие пушится только при изменении координат/кнопок
static void gui_push_mouse_events(void)
{
    int idx = -1;
    if (gui_grab >= 0)
    {
        if (!wins[gui_grab].used || !wins[gui_grab].gui)
        {
            gui_grab = -1;
        }
        else
        {
            idx = gui_grab;
            if (last_buttons == 0) gui_grab = -1;   //Отпускание - последнее событие захвата
        }
    }
    if (idx < 0)
    {
        for (int zi = z_count - 1; zi >= 0; zi--)
        {
            chorus_win_t *tw = &wins[z_order[zi]];
            if (tw->gui && mouse_x >= tw->x && mouse_x < tw->x + tw->w &&
                    mouse_y >= tw->y && mouse_y < tw->y + tw->h)
            {
                idx = z_order[zi];
                break;
            }
        }
    }
    if (idx < 0) return;

    chorus_win_t *w = &wins[idx];
    if (!w->gui || w->win_id == 0) return;

    int32_t gx, gy;
    gui_face_origin(w, &gx, &gy);
    int32_t cx = (int32_t)mouse_x - gx;
    int32_t cy = (int32_t)mouse_y - gy;
    uint32_t btn = last_buttons;

    if (cx == w->ev_mx && cy == w->ev_my && btn == w->ev_btn) return;   //Без изменений
    w->ev_mx = cx;
    w->ev_my = cy;
    w->ev_btn = btn;

    uint32_t ev = utty_win_ev_mouse(cx, cy, btn);
    //Разделяемый канвас: Кольцо заголовка пишем сами
    if (w->sh_va)
    {
        if (utty_sh_alive(w->sh_va, w->gui_w, w->gui_h, w->gui_cpp))
        {
            utty_sh_ev_push(w->sh_va, ev);
        }
        else
        {
            w->sh_va = 0;   //Слот мертв - следующий кадр идет через WIN_QUERY
        }
        return;
    }
    utty_win_push_events(w->win_id, &ev, 1);
}

//Смена формы курсора (стрелка/перемещение/ресайз) при изменении контекста.
//Прямоугольники старого и нового курсора - в зону перерисовки
static void update_cursor_shape(void)
{
    uint32_t want = UGUI_CURSOR_ARROW;
    if (rsz_win >= 0)
    {
        want = UGUI_CURSOR_RESIZE_NWSE;
    }
    else if (drag_win >= 0)
    {
        want = UGUI_CURSOR_MOVE;
    }
    else if (z_count > 0)
    {
        //Уголок верхнего окна под курсором - курсор ресайза
        chorus_win_t *tw = &wins[z_order[z_count - 1]];
        if (win_rsz_at(tw, mouse_x, mouse_y)) want = UGUI_CURSOR_RESIZE_NWSE;
    }
    if (want == cur_cursor) return;

    int32_t rx, ry, rw, rh;
    ugui_cursor_screen_rect(mouse_x, mouse_y, cur_cursor, &rx, &ry, &rw, &rh, &cnv);
    dmg_rect(rx, ry, rw, rh);
    ugui_cursor_screen_rect(mouse_x, mouse_y, want, &rx, &ry, &rw, &rh, &cnv);
    dmg_rect(rx, ry, rw, rh);
    cur_cursor = want;
}

static void handle_mouse(void)
{
    u_mouse_state_t ms;
    uint32_t press_seq = last_press_seq;
    int16_t press_px = 0, press_py = 0;
    uint32_t press_pt = 0;
    if (mouse_sh)
    {
        //Разделяемая мышь: Срез состояния страницы.
        //Seqlock: Версия до/после чтения полей - тик ядра посреди среза
        //(страница обновляется 100 Гц и только при изменении состояния, коллизия редка) -
        //перечитываем, после 4 попыток берем как есть (сдвиг координат на тик - косметика кадра)
        for (int tries = 0; tries < 4; tries++)
        {
            uint32_t gen = mouse_sh->dirty_generation;
            ms.x            = (int16_t)mouse_sh->x;
            ms.y            = (int16_t)mouse_sh->y;
            ms.buttons      = (uint8_t)mouse_sh->buttons;
            ms.device_count = (uint8_t)mouse_sh->device_count;
            press_seq       = mouse_sh->press_seq;
            press_px        = (int16_t)mouse_sh->press_x;
            press_py        = (int16_t)mouse_sh->press_y;
            press_pt        = mouse_sh->press_tick;
            if (gen == mouse_sh->dirty_generation) break;
        }
        //Мыши нет (драйвер не поднялся) либо первый тик еще не прошел:
        //состояния нет - курсор не трогаем (как до первого успешного прилета poll)
        if (ms.device_count == 0) return;
    }
    else
    {
        //Фолбэк: Опрос через syscall. ABI v3 отдает вместе с состоянием
        //накопительный счетчик нажатий и позицию последнего нажатия.
        if (u_mouse_poll(&ms) != 0) return;
        if (ms.device_count == 0) return;
        press_seq = ms.press_seq;
        press_px  = ms.press_x;
        press_py  = ms.press_y;
        press_pt  = get_ticks();   //тик нажатия не известен - тик опроса
    }
    have_mouse = 1;

    //Нажатия левой кнопки с прошлого опроса:
    //Дельта счетчика (страница - учет ядра, фолбэк - накопительный счетчик драйвера).
    //Клик, у которого фаза нажатия целиком легла между двумя опросами, не пропадает
    uint32_t press_delta = press_seq - last_press_seq;
    last_press_seq = press_seq;

    int16_t nx = ms.x, ny = ms.y;
    uint8_t btn = ms.buttons;

    if (nx != mouse_x || ny != mouse_y)
    {
        //Старый и новый прямоугольники курсора - в зону перерисовки
        int32_t rx, ry, rw, rh;
        ugui_cursor_screen_rect(mouse_x, mouse_y, cur_cursor,
                                &rx, &ry, &rw, &rh, &cnv);
        dmg_rect(rx, ry, rw, rh);
        ugui_cursor_screen_rect(nx, ny, cur_cursor, &rx, &ry, &rw, &rh, &cnv);
        dmg_rect(rx, ry, rw, rh);
        mouse_x = nx;
        mouse_y = ny;
    }

    if (rsz_win >= 0)
    {
        chorus_win_t *w = &wins[rsz_win];
        if (!(btn & U_MOUSE_BTN_LEFT) || !w->used)
        {
            //Отпускание: В контурном режиме применяем накопленный размер одним шагом
            //(без промежуточных перевыделений буферов и перерисовок клиента),
            //в обычном размер уже применен
            int commit = (cfg_outline_drag && rub_rsz_have && w->used);
            rsz_win = -1;
            rub_rsz_have = 0;
            if (commit)
            {
                if (w->gui)
                {
                    if (rub_rsz_cw != w->gui_w || rub_rsz_chh != w->gui_h)
                    {
                        if (utty_win_resize(w->win_id, rub_rsz_cw, rub_rsz_chh) == WM_OK)
                        {
                            dmg_rect(w->x, w->y, w->w, w->h);
                            w->w = rub_rsz_w;
                            w->h = rub_rsz_h;
                            dmg_rect(w->x, w->y, w->w, w->h);
                        }
                    }
                }
                else
                {
                    if (rub_rsz_cols != w->view_cols || rub_rsz_rows != w->view_rows)
                    {
                        if (utty_tty_resize(w->tty_id, rub_rsz_cols, rub_rsz_rows) == WM_OK)
                        {
                            win_ensure_cells(w, rub_rsz_cols, rub_rsz_rows);
                            w->view_cols = rub_rsz_cols;
                            w->view_rows = rub_rsz_rows;
                            dmg_rect(w->x, w->y, w->w, w->h);
                            w->w = rub_rsz_w;
                            w->h = rub_rsz_h;
                            dmg_rect(w->x, w->y, w->w, w->h);
                        }
                    }
                }
            }
        }
        else if (cfg_outline_drag)
        {
            //Контурный режим: Считаем целевой размер и показываем его рамкой,
            //само окно (и его контент) не трогаем до отпускания
            int32_t nw = (int32_t)mouse_x - rsz_dx - w->x;
            int32_t nh = (int32_t)mouse_y - rsz_dy - w->y;

            if (w->gui)
            {
                int32_t cw = nw - CH_BODY_LEFT - CH_BODY_RIGHT;
                int32_t chh = nh - CH_BODY_TOP - CH_BODY_BOTTOM;
                if (cw < CH_GUI_MIN_W) cw = CH_GUI_MIN_W;
                if (chh < CH_GUI_MIN_H) chh = CH_GUI_MIN_H;
                if (cw > (int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT)
                    cw = (int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT;
                if (chh > (int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM)
                    chh = (int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM;
                if ((int64_t)cw * (int64_t)chh > (int64_t)WM_GUI_MAX_PIX)
                {
                    chh = (int32_t)(WM_GUI_MAX_PIX / (uint32_t)cw);
                    if (chh < CH_GUI_MIN_H) chh = CH_GUI_MIN_H;
                }
                rub_rsz_cw = (uint32_t)cw;
                rub_rsz_chh = (uint32_t)chh;
                rub_rsz_w = cw + CH_BODY_LEFT + CH_BODY_RIGHT;
                rub_rsz_h = chh + CH_BODY_TOP + CH_BODY_BOTTOM;
            }
            else
            {
                uint32_t cw = (uint32_t)w->cell_w ? w->cell_w : 8;
                uint32_t chh = (uint32_t)w->cell_h ? w->cell_h : 8;
                int32_t cols = (nw - CH_BODY_LEFT - CH_BODY_RIGHT) / (int32_t)cw;
                int32_t rows = (nh - CH_BODY_TOP - CH_BODY_BOTTOM) / (int32_t)chh;
                if (cols < 4)  cols = 4;
                if (rows < 2)  rows = 2;
                if (cols > (int32_t)CH_CONSOLE_COLS) cols = (int32_t)CH_CONSOLE_COLS;
                if (rows > (int32_t)CH_CONSOLE_ROWS) rows = (int32_t)CH_CONSOLE_ROWS;
                if (cols * (int32_t)cw + CH_BODY_LEFT + CH_BODY_RIGHT > (int32_t)scr_w)
                    cols = ((int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT) / (int32_t)cw;
                if (rows * (int32_t)chh + CH_BODY_TOP + CH_BODY_BOTTOM > (int32_t)scr_h)
                    rows = ((int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM) / (int32_t)chh;
                rub_rsz_cols = (uint32_t)cols;
                rub_rsz_rows = (uint32_t)rows;
                rub_rsz_w = (int32_t)(cols * (int32_t)cw) + CH_BODY_LEFT + CH_BODY_RIGHT;
                rub_rsz_h = (int32_t)(rows * (int32_t)chh) + CH_BODY_TOP + CH_BODY_BOTTOM;
            }
            rub_rsz_have = 1;
        }
        else
        {
            //Новый размер: Правый/нижний край следует за курсором.
            int32_t nw = (int32_t)mouse_x - rsz_dx - w->x;
            int32_t nh = (int32_t)mouse_y - rsz_dy - w->y;

            if (w->gui)
            {
                //GUI-окно: Контент = рамка минус декор,
                //реальный размер изменяет WM_OP_WIN_RESIZE, клиент перерисовывает канвас
                int32_t cw = nw - CH_BODY_LEFT - CH_BODY_RIGHT;
                int32_t chh = nh - CH_BODY_TOP - CH_BODY_BOTTOM;
                if (cw < CH_GUI_MIN_W) cw = CH_GUI_MIN_W;
                if (chh < CH_GUI_MIN_H) chh = CH_GUI_MIN_H;
                if (cw > (int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT)
                    cw = (int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT;
                if (chh > (int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM)
                    chh = (int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM;
                if ((int64_t)cw * (int64_t)chh > (int64_t)WM_GUI_MAX_PIX)
                {
                    //Лимит пикселей слота: Ужмем высоту пропорционально
                    chh = (int32_t)(WM_GUI_MAX_PIX / (uint32_t)cw);
                    if (chh < CH_GUI_MIN_H) chh = CH_GUI_MIN_H;
                }
                cw -= cw % CH_GUI_RSZ_STEP;
                chh -= chh % CH_GUI_RSZ_STEP;
                if (cw != (int32_t)w->gui_w || chh != (int32_t)w->gui_h)
                {
                    if (utty_win_resize(w->win_id, (uint32_t)cw, (uint32_t)chh) == WM_OK)
                    {
                        //Размер окна подгоняется под контент точно.
                        //gui_w/gui_h/gui_buf обновит gui_scan
                        dmg_rect(w->x, w->y, w->w, w->h);
                        w->w = cw + CH_BODY_LEFT + CH_BODY_RIGHT;
                        w->h = chh + CH_BODY_TOP + CH_BODY_BOTTOM;
                        dmg_rect(w->x, w->y, w->w, w->h);
                    }
                }
            }
            else
            {
                //Терминал: Размер окна привязывается к целым знакоместам,
                //консоль изменяет WM_OP_TTY_RESIZE (видимый размер сетки)
                uint32_t cw = (uint32_t)w->cell_w ? w->cell_w : 8;
                uint32_t chh = (uint32_t)w->cell_h ? w->cell_h : 8;
                int32_t cols = (nw - CH_BODY_LEFT - CH_BODY_RIGHT) / (int32_t)cw;
                int32_t rows = (nh - CH_BODY_TOP - CH_BODY_BOTTOM) / (int32_t)chh;
                if (cols < 4)  cols = 4;
                if (rows < 2)  rows = 2;
                if (cols > (int32_t)CH_CONSOLE_COLS) cols = (int32_t)CH_CONSOLE_COLS;
                if (rows > (int32_t)CH_CONSOLE_ROWS) rows = (int32_t)CH_CONSOLE_ROWS;
                if (cols * (int32_t)cw + CH_BODY_LEFT + CH_BODY_RIGHT > (int32_t)scr_w)
                    cols = ((int32_t)scr_w - CH_BODY_LEFT - CH_BODY_RIGHT) / (int32_t)cw;
                if (rows * (int32_t)chh + CH_BODY_TOP + CH_BODY_BOTTOM > (int32_t)scr_h)
                    rows = ((int32_t)scr_h - CH_BODY_TOP - CH_BODY_BOTTOM) / (int32_t)chh;
                if (cols != (int32_t)w->view_cols || rows != (int32_t)w->view_rows)
                {
                    if (utty_tty_resize(w->tty_id, (uint32_t)cols, (uint32_t)rows) == WM_OK)
                    {
                        dmg_rect(w->x, w->y, w->w, w->h);
                        w->w = (int32_t)(cols * cw) + CH_BODY_LEFT + CH_BODY_RIGHT;
                        w->h = (int32_t)(rows * chh) + CH_BODY_TOP + CH_BODY_BOTTOM;
                        //view_cols/rows/cells обновит главный цикл (TTY_QUERY)
                        dmg_rect(w->x, w->y, w->w, w->h);
                    }
                }
            }
        }
        last_buttons = btn;
        update_cursor_shape();
        return;
    }

    if (drag_win >= 0)
    {
        chorus_win_t *w = &wins[drag_win];
        if (!(btn & U_MOUSE_BTN_LEFT))
        {
            //Отпускание: В контурном режиме применяем накопленную позицию одним шагом
            if (cfg_outline_drag && rub_drag_have && w->used &&
                    (rub_drag_x != w->x || rub_drag_y != w->y))
            {
                dmg_rect(w->x, w->y, w->w, w->h);
                w->x = rub_drag_x;
                w->y = rub_drag_y;
                dmg_rect(w->x, w->y, w->w, w->h);
            }
            rub_drag_have = 0;
            drag_win = -1;
        }
        else if (cfg_outline_drag)
        {
            //Контурный режим: Только копим позицию - окно и фон не перерисовываем,
            //рамку рисует rubber_update в фазе перерисовки
            int32_t tx = (int32_t)mouse_x - drag_ox;
            int32_t ty = (int32_t)mouse_y - drag_oy;
            if (tx < 0) tx = 0;
            if (ty < 0) ty = 0;
            if (tx + w->w > (int32_t)scr_w) tx = (int32_t)scr_w - w->w;
            if (ty + w->h > (int32_t)scr_h) ty = (int32_t)scr_h - w->h;
            if (tx < 0) tx = 0;
            if (ty < 0) ty = 0;
            rub_drag_x = tx;
            rub_drag_y = ty;
            rub_drag_have = 1;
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
        gui_push_mouse_events();   //При перетаскивании клиент должен видеть движения
        update_cursor_shape();
        return;
    }

    //Нажатие: дельта счетчика (страница - учет ядра, фолбэк - драйвер).
    //Несколько нажатий в одном промежутке (дельта 2 и больше) - двойной клик:
    //оба нажатия легли между соседними опросами
    int pressed = (press_delta != 0);
    //Страховка фолбэка: Драйвер без ABI v3 (счетчик всегда 0) -
    //нажатие ловим переходом кнопки между опросами, позиция - кадра
    int16_t px = press_px;
    int16_t py = press_py;
    if (!mouse_sh && !pressed &&
            (btn & U_MOUSE_BTN_LEFT) && !(last_buttons & U_MOUSE_BTN_LEFT))
    {
        pressed = 1;
        px = mouse_x;
        py = mouse_y;
    }

    //Тик нажатия: страница отдает тик учета нажатия.
    //Если поле не живое (0 - страница не публикует тик),
    //меряем тиком опроса: Лучше слегка неточное окно, чем всегда проваленная проверка времени
    uint32_t ptref = press_pt ? press_pt : get_ticks();

    if (btn & U_MOUSE_BTN_LEFT)
    {
        if (pressed) handle_press(px, py, press_delta >= 2, ptref);
        else         handle_hold(mouse_x, mouse_y);
    }
    else if (pressed)
    {
        //Клик целиком лег между опросами: кнопка уже отпущена,
        //обрабатываем нажатие и отпускание одной парой
        handle_press(px, py, press_delta >= 2, ptref);
        handle_release(mouse_x, mouse_y);
    }
    else if (last_buttons & U_MOUSE_BTN_LEFT)
    {
        handle_release(mouse_x, mouse_y);
    }
    last_buttons = btn;

    update_btn_hover();
    gui_push_mouse_events();
    update_cursor_shape();
}

//--- Ввод: Клавиатура (только глобальные хоткеи из кольца tty WM) ---

static void handle_keys(void)
{
    //Разделяемая страница клавиатуры (WM_OP_KBD_MAP)
    //press_count = 0 - событий нажатия в очереди нет (могут стоять только отпускания после
    //последнего нажатия - хоткеям они не нужны)
    if (kbd_sh && kbd_sh->press_count == 0) return;
    while (u_kbhit())
    {
        uint32_t ev = u_read_scancode();
        if (ev == 0) break;
        uint8_t sc = (uint8_t)(ev & 0xFF);
        uint8_t ty = (uint8_t)((ev >> 8) & 0xFF);
        if (ty != WM_KBD_PRESS) continue;

        //Запрос останова (halt уперся в открытые файлы, WM_KBD_EV_SHUTDOWN):
        //Гасим собственный лог - держатель файла закрывает его сам.
        //Система продолжает работать, остановит ее повторный halt
        if (sc == WM_KBD_EV_SHUTDOWN_SC)
        {
            ch_dbg_halt_log();
            continue;
        }

        if (sc == CH_KEY_F2)
        {
            //Новое окно "Терминал" (первый ярлык, без него - shell из конфига)
            open_window(sc_count > 0 ? &scs[0] : NULL);
        }
        else if (sc == CH_KEY_F3)
        {
            if (z_count > 0) close_window(z_order[z_count - 1], "F3");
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

    //Каретка видна только в режиме редактора строки, как в консоли ядра:
    //cooked-набор STDIN или редактор Ring 3 (Сехмет).
    //Приложения без ввода строки (arcom и т.п.) каретку не показывают -
    //в прямой консоли ядро для них каретку тоже не рисует
    if (!info->kernel_line_active && !info->line_edit_active) on = 0;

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

    //Новый прямоугольник: По последней известной геометрии сетки окна
    if (cur_shown)
    {
        cur_rx = w->grid_x + (int32_t)(col * w->cell_w);
        cur_ry = w->grid_y + (int32_t)(row * w->cell_h);
        cur_rw = (int32_t)w->cell_w;
        cur_rh = (int32_t)w->cell_h;
        dmg_rect(cur_rx, cur_ry, cur_rw, cur_rh);
    }
}

//--- Процессы: Один список вместо WAIT_PID по каждому окну ---

//TASK_TERMINATED из include-kernel/task.h (ABI-копия, список PROC_OP_LIST
//отдает состояние записи как есть)
#define CH_TASK_TERMINATED   3

#define CH_PROCS_MAX         64
#define CH_PROCS_SCAN_TICKS  8
//Сколько подряд сканов подряд pid должен отсутствовать в списке PROC_OP_LIST,
//прежде чем окно закроется как "процесс умер". Один сбойный скан
//(гонка обхода кольца задач в ядре) - не приговор
#define CH_PROC_MISS_MAX     3
static wm_proc_info_t    ch_procs[CH_PROCS_MAX];
//Скан списка процессов: раз в CH_PROCS_SCAN_TICKS тиков,
//между сканами проверки идут по последнему срезу (proc_scan_n)
static uint32_t          proc_scan_at = 0;
static int               proc_scan_ok = 0;
static uint32_t          proc_scan_n = 0;

//Жив ли процесс по списку PROC_OP_LIST (1 = жив, 0 = завершился/умирает).
//Задача в состоянии TASK_TERMINATED еще стоит в кольце готовых, но уже умирает -
//окно закрываем
static int ch_proc_alive(uint32_t nprocs, uint32_t pid)
{
    if (pid == 0) return 1;   //на всякий случай: pid 0 у chorus не бывает
    for (uint32_t i = 0; i < nprocs; i++)
    {
        if (ch_procs[i].pid == pid)
        {
            return (ch_procs[i].state != CH_TASK_TERMINATED) ? 1 : 0;
        }
    }
    return 0;
}

//--- Конфиг ---

static void load_config(void)
{
    strcpy(cfg_shell, WM_DEFAULT_SHELL);
    cfg_wallpaper[0] = '\0';
    strcpy(cfg_wallpaper_flag, "stretch");
    strcpy(cfg_atlas, ATLAS_DEFAULT);
    strcpy(cfg_cursors, CURSORS_DEFAULT);

    //Дефолтный фон терминалов - дефолтный bgcolor консоли ядра:
    //{console} bgcolor из boot.cfg, то же значение ядро грузит в console_bgcolor
    //(kconsole_reconfigure).
    //Параметр term_bg в config.cfg перекрывает его
    cfg_file_t *bcfg = cfg_open(BOOT_CFG_PATH, FS_OPEN_READ, true);
    if (bcfg)
    {
        cfg_term_bg = cfg_read_hex(bcfg, "console", "bgcolor", cfg_term_bg);
        cfg_close(bcfg);
    }

    cfg_file_t *cfg = cfg_open(WM_CFG_PATH, FS_OPEN_READ, true);
    if (!cfg) return;
    cfg_read_string(cfg, "wm", "shell", WM_DEFAULT_SHELL, cfg_shell, sizeof(cfg_shell));
    cfg_read_string(cfg, "wm", "wallpaper", "", cfg_wallpaper, sizeof(cfg_wallpaper));
    cfg_read_string(cfg, "wm", "wallpaper_flag", "stretch", cfg_wallpaper_flag, sizeof(cfg_wallpaper_flag));
    cfg_read_string(cfg, "wm", "atlas", ATLAS_DEFAULT, cfg_atlas, sizeof(cfg_atlas));
    cfg_read_string(cfg, "wm", "cursors", CURSORS_DEFAULT, cfg_cursors, sizeof(cfg_cursors));
    cfg_desktop_bg = cfg_read_hex(cfg, "wm", "desktop_bg", cfg_desktop_bg);
    cfg_term_bg    = cfg_read_hex(cfg, "wm", "term_bg", cfg_term_bg);
    cfg_outline_drag = cfg_read_int(cfg, "wm", "outline_drag", 1);
    cfg_debug_log  = cfg_read_int(cfg, "wm", "debug_log", 0);
    //Окно двойного клика ярлыков: миллисекунды между двумя нажатиями.
    //Клампится в допустимые пределы и переводится в тики таймера (10 мс за тик)
    int dbl_ms = cfg_read_int(cfg, "wm", "double_click_ms", DC_MS_DEFAULT);
    if (dbl_ms < DC_MS_MIN) dbl_ms = DC_MS_MIN;
    if (dbl_ms > DC_MS_MAX) dbl_ms = DC_MS_MAX;
    cfg_dbl_ticks = (uint32_t)((dbl_ms + 9) / 10);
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

    //Регистрация: Экран отныне принадлежит chorus
    if (utty_register() != WM_OK)
    {
        printf("chorus: Регистрация не удалась (уже запущен другой WM? вход не выполнен?)\n");
        return 1;
    }

    //Прямой LFB: Видеопамять в Ring 3 - композитинг без SYS_FB_BLIT.
    //Не замапилось (параметры не сошлись) - останемся на SYS_FB_BLIT:
    //Вывод пойдет через ch_screen_blit одинаково в обоих случаях
    wm_fb_map_arg_t fbm;
    if (utty_fb_map(&fbm) == WM_OK && fbm.va != 0 &&
            fbm.w == cnv.w && fbm.h == cnv.h && fbm.cpp == cnv.cpp)
    {
        fb_va    = (uint8_t *)fbm.va;
        fb_pitch = fbm.pitch;
    }
    ch_dbg(fb_va ? "chorus: Framebuffer замаплен напрямую\n" : "chorus: Framebuffer через SYS_FB_BLIT\n");

    //Разделяемая мышь: Cтраница состояния курсора. Не замапилось (не хватило страниц) -
    //останемся на SYS_MOUSE_POLL: Обработка мыши одинакова в обоих случаях
    wm_mouse_map_arg_t mm;
    if (utty_mouse_map(&mm) == WM_OK && mm.sh_va != 0)
    {
        mouse_sh = (const volatile wm_mouse_shdr_t *)mm.sh_va;
    }
    ch_dbg(mouse_sh ? "chorus: Мышь замаплена напрямую\n" : "chorus: Мышь через SYS_MOUSE_POLL\n");

    //Разделяемая клавиатура:
    //Страница-зеркало очереди клавиатуры chorus.
    //Не замапилось - останемся на SYS_KBD_HIT каждый проход главного цикла
    wm_kbd_map_arg_t km;
    if (utty_kbd_map(&km) == WM_OK && km.sh_va != 0)
    {
        kbd_sh = (const volatile wm_kbd_shdr_t *)km.sh_va;
    }
    ch_dbg(kbd_sh ? "chorus: Клавиатура замаплена напрямую\n" : "chorus: Клавиатура через SYS_KBD_HIT\n");

    //Разделяемая сводка GUI-слотов:
    //Страница-зеркало множества слотов.
    //Не замапилось - останемся на WIN_SCAN каждый проход главного цикла
    wm_state_map_arg_t sm;
    if (utty_state_map(&sm) == WM_OK && sm.sh_va != 0)
    {
        state_sh = (const volatile wm_state_shdr_t *)sm.sh_va;
    }
    ch_dbg(state_sh ? "chorus: Сводка слотов замаплена напрямую\n" : "chorus: Сводка слотов через WIN_SCAN\n");

    if (mouse_sh)
    {
        //Срез счетчика нажатий на старте:
        //Клики до запуска WM не должны открывать окна (дельта от нуля была бы ложным нажатием)
        last_press_seq = mouse_sh->press_seq;
    }
    else
    {
        //Фолбэк SYS_MOUSE_POLL:
        //Тот же срез по счетчику драйвера (ABI v3) - клики в glogin до запуска WM не должны считаться нажатием
        u_mouse_state_t ms0;
        if (u_mouse_poll(&ms0) == 0) last_press_seq = ms0.press_seq;
    }

    ch_dbg("chorus: Запущен\n");

    //stdin WM - в raw: Глобальные хоткеи читаем сами
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);

    uint32_t hotkeys[3] =
    {
        CH_KEY_F2 | (WM_KBD_PRESS << 8),
        CH_KEY_F3 | (WM_KBD_PRESS << 8),
        CH_KEY_F5 | (WM_KBD_PRESS << 8)
    };
    utty_hotkey_set(hotkeys, 3);

    u_mouse_set_pos((int16_t)(scr_w / 2), (int16_t)(scr_h / 2));

    //Рабочий стол стартует пустым
    //Окно открывает пользователь: Двойной клик по ярлыку или F2 - "Терминал",
    //F3 - закрыть окно, F5 - фокус по кругу

    dmg_all();

    for (;;)
    {
        //1) Глобальные хоткеи
        handle_keys();

        //2) GUI-окна клиентов: Новые слоты и исчезнувшие (канал клиент -> WM)
        gui_scan();

        //3) Мышь (фокус/перетаскивание/кнопки/ярлыки + события GUI-окнам)
        handle_mouse();

        //4) Завершенные дочерние процессы: Приложение завершилось - окно закрывается.
        //Список - раз в CH_PROCS_SCAN_TICKS тиков, сбой - пропуск проверки.
        //Приговор выносится только после CH_PROC_MISS_MAX подряд подтвержденных сканов
        uint32_t now = get_ticks();
        int scan_fresh = 0;
        if (!proc_scan_ok || now - proc_scan_at >= CH_PROCS_SCAN_TICKS)
        {
            proc_scan_at = now;
            scan_fresh = 1;
            proc_scan_ok = (uproc_list(ch_procs, CH_PROCS_MAX, &proc_scan_n) == WM_OK);
            if (!proc_scan_ok) ch_dbg("uproc_list failed\n");
        }
        //Счетчик промахов тикает только по свежим сканам
        if (proc_scan_ok && scan_fresh)
        {
            for (int i = 0; i < WM_MAX_WINDOWS; i++)
            {
                if (!wins[i].used) continue;
                if (ch_proc_alive(proc_scan_n, wins[i].pid))
                {
                    wins[i].miss = 0;
                    continue;
                }
                wins[i].miss++;
                if (wins[i].miss < CH_PROC_MISS_MAX) continue;

                //Диагностика приговора:
                //pid нет в списке (uproc_list его не отдал - DAC/усечение) или процесс TERMINATED
                uint32_t st = 0xFFFFFFFFu;
                int found = 0;
                for (uint32_t k = 0; k < proc_scan_n; k++)
                {
                    if (ch_procs[k].pid == wins[i].pid)
                    {
                        st = ch_procs[k].state;
                        found = 1;
                        break;
                    }
                }
                char b[160]; int p = 0;
                strcpy(b, "proc dead pid="); p = 14;
                uitoa(wins[i].pid, b + p, 10); p += strlen(b + p);
                strcpy(b + p, found ? " state=" : " NOT-IN-LIST n=");
                p += strlen(b + p);
                if (found) { uitoa(st, b + p, 10); p += strlen(b + p); }
                else       { uitoa(proc_scan_n, b + p, 10); p += strlen(b + p); }
                //Дамп pid-ов последнего скана: видно, что именно вернул список
                strcpy(b + p, " scan["); p += 6;
                for (uint32_t k = 0; k < proc_scan_n && p < 140; k++)
                {
                    if (k) b[p++] = ' ';
                    uitoa(ch_procs[k].pid, b + p, 10); p += strlen(b + p);
                }
                b[p++] = ']';
                b[p++] = '\n'; b[p] = 0;
                ch_dbg(b);
                close_window(i, "proc-dead");
            }

            //4b) Умершие процессы GUI-ярлыков: Окно уже закрыто gui_scan по слоту,
            //здесь освобождаем сам слот tty (окна у него не было)
            for (int i = 0; i < SHORTCUTS_MAX; i++)
            {
                if (!bgprocs[i].used) continue;
                if (ch_proc_alive(proc_scan_n, bgprocs[i].pid))
                {
                    bgprocs[i].miss = 0;
                    continue;
                }
                bgprocs[i].miss++;
                if (bgprocs[i].miss < CH_PROC_MISS_MAX) continue;
                {
                    char b[96]; int p = 0;
                    strcpy(b, "bgproc dead pid="); p = 16;
                    uitoa(bgprocs[i].pid, b + p, 10); p += strlen(b + p);
                    strcpy(b + p, " n="); p += 3;
                    uitoa(proc_scan_n, b + p, 10); p += strlen(b + p);
                    b[p++] = '\n'; b[p] = 0;
                    ch_dbg(b);
                }
                utty_tty_close(bgprocs[i].slot);
                bgprocs[i].used = 0;
            }
        }

        //5) Состояние терминалов: Изменения сетки + курсор верхнего окна.
        //Разделяемая сетка:
        //Версия/курсор читаются из заголовка слота, TTY_QUERY - только при смене версии
        //(bbox, свежие значения), пока терминал молчит, окно обходится без системных вызовов
        for (int zi = 0; zi < z_count; zi++)
        {
            int idx = z_order[zi];
            chorus_win_t *w = &wins[idx];
            if (w->gui) continue;   //GUI-окна не читают tty (иначе сбивают
                                    //bbox/версию терминала того же слота)
            wm_tty_info_t info;
            int have_info = 0;
            const wm_tty_shdr_t *sh = utty_tty_shdr(w->tty_sh_va);
            if (sh)
            {
                if (sh->dirty_generation != w->last_gen)
                {
                    //Смена сетки: Запрос ядру - bbox и самый свежий срез
                    //состояния (ядро заодно освежает заголовок)
                    if (utty_tty_query(w->tty_id, 1, &info) == WM_OK)
                    {
                        have_info = 1;
                    }
                }
                else
                {
                    tty_info_from_shdr(sh, &info);
                    have_info = 1;
                }
            }
            else if (utty_tty_query(w->tty_id, 1, &info) == WM_OK)
            {
                have_info = 1;   //Запрос каждый кадр
            }
            if (!have_info) continue;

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
                if (info.bbox_rows && info.bbox_cols)
                {
                    //Прямоугольник изменений сетки -> пиксели (геометрия окна текущая),
                    //мигание курсора/вывод строки не перерисовывают все окно
                    int32_t gx, gy;
                    term_grid_origin(w, &gx, &gy);
                    dmg_rect(gx + (int32_t)(info.bbox_col * w->cell_w),
                             gy + (int32_t)(info.bbox_row * w->cell_h),
                             (int32_t)(info.bbox_cols * w->cell_w),
                             (int32_t)(info.bbox_rows * w->cell_h));
                }
                else
                {
                    dmg_rect(w->x, w->y, w->w, w->h);
                }
            }

            if (zi == z_count - 1 &&
                    !(cfg_outline_drag && (drag_win == idx || rsz_win == idx)))
            {
                update_cursor_state(w, &info);   //В контурном режиме у перетаскиваемого окна
            }                                    //каретка не мигает - без перерисовок
        }

        //6) Перерисовка накопленных прямоугольников повреждения
        for (int i = 0; i < dmg_n; i++)
        {
            composite_region(dmg_r[i].x, dmg_r[i].y,
                             dmg_r[i].x + dmg_r[i].w - 1, dmg_r[i].y + dmg_r[i].h - 1);
        }
        dmg_reset();

        //Контур перетаскивания/ресайза - поверх всего, последним
        rubber_update();

        yield();
    }

    ugui_canvas_free(&cnv);
    ugui_atlas_free(&atlas);
    ugui_atlas_free(&cursors);
    return 0;
}
