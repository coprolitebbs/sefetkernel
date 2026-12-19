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

/*
 * dscr.c — скринсейвер "Ядерная триада" для Sefet OS.
 *
 * Из позиций в пределах РФ, США и Европы стартуют баллистические ракеты,
 * часть запусков сопровождается противоракетами с расчетной точкой встречи.
 * Когда первый обмен завершен, система «Периметр» выпускает багровый
 * ретранслятор: он идет через всю страну — из района Москвы на Камчатку,
 * по мере его пролета из РФ уходит повторный удар, США отвечает
 * собственным залпом.
 */

#include "../../include/ustd.h"
#include "../../include/ugraph.h"
#include "../../include/umemory.h"
#include "../../include/syscall.h"
#include <stdint.h>

// ============================================================
// Конфигурация (правится по вкусу)
// ============================================================
#define DSCR_WAVE_PAUSE_SEC      20    // пауза между циклами, секунд (с отсчетом)
#define DSCR_MISSILES_RU         30    // ракет из РФ за цикл (первый обмен)
#define DSCR_MISSILES_US         18    // ракет из США за цикл
#define DSCR_MISSILES_EU_MIN      3    // ракет из Европы за цикл: минимум
#define DSCR_MISSILES_EU_MAX      5    // ...и максимум
#define DSCR_RU_TO_EU_PERCENT    35    // доля ракет РФ, целящих в Европу, %
#define DSCR_RU_TGT_WEST_PERCENT 75    // доля целей в РФ на западе страны, %
#define DSCR_SECOND_RU_MIN       10    // «повторный удар» из РФ: минимум ракет
#define DSCR_SECOND_RU_MAX       20    // ...и максимум
#define DSCR_US_RESPONSE_MIN      3    // ответный залп США: минимум ракет
#define DSCR_US_RESPONSE_MAX      5    // ...и максимум
#define DSCR_PERIM_FLIGHT_TICKS  900   // полет ракеты «Периметра» (9 c)
#define DSCR_ABM_PROB_PERCENT    35    // шанс противоракеты на запуск, %
#define DSCR_LAUNCH_SPREAD_TICKS 800   // разброс запусков внутри цикла (100 Гц)
#define DSCR_FLIGHT_MIN_TICKS    600   // минимальное время полета (6 c)
#define DSCR_FLIGHT_VAR_TICKS    600   // + случайная добавка (еще до 6 c)
#define DSCR_MSG_LIFETIME_TICKS  250   // время жизни бегущей надписи (2.5 c)
#define DSCR_MAX_MSGS            8
#define DSCR_MAX_BOOMS           48
#define DSCR_MAX_MISSILES        160   // с запасом на второй обмен и противоракеты
#define DSCR_INTERCEPT_RADIUS    8     // радиус подрыва противоракеты, px

// ============================================================
// Палитра
// ============================================================
#define COL_BG          0x0005070A   // поле экрана (почти черный)
#define COL_GRID        0x00161F26   // координатная сетка
#define COL_LAND        0x00A8B0AC   // континенты (светлый серо-белый)
#define COL_LAND_EDGE   0x00DDE6E2   // береговая линия
#define COL_FRAME       0x003C4A46   // рамка карты и метки позиций
#define COL_TRAJ_RU     0x00FF7A18   // дуги из РФ (оранжевый)
#define COL_TRAJ_US     0x00FFC24A   // дуги из США (янтарный)
#define COL_TRAJ_EU     0x0048D068   // дуги из Европы (зеленый)
#define COL_PERIM       0x00FF1E28   // ракета «Периметра» (багровый)
#define COL_ABM         0x0058C8FF   // противоракеты (циан)
#define COL_FLASH       0x00FFF6D8   // вспышка (белый каленый)
#define COL_RING        0x00FF8C2A   // ударная волна
#define COL_CRATER      0x002E2620   // выжженная воронка
#define COL_CRATER_RIM  0x006B3A14   // кайма воронки
#define COL_ALERT       0x00FF4038   // тревожные надписи (красный)
#define COL_LED         0x00FF2E20   // цифровые табло
#define COL_TEXT        0x00D8E0DC   // служебный текст

// ============================================================
// Мелкая libc (self-contained, без внешних зависимостей)
// ============================================================
static void d_memset32(uint32_t *d, uint32_t v, int n)
{
    while (n-- > 0) *d++ = v;
}

static void d_memcpy(void *dst, const void *src, int n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n-- > 0) *d++ = *s++;
}

//Число кодпойнтов UTF-8 (ширина строки на экране в знакоместах)
static int utf8_cps(const char *s)
{
    int n = 0;
    while (*s) {
        if ((*s & 0xC0) != 0x80) n++;   // байт-заголовок символа
        s++;
    }
    return n;
}

//Целочисленный корень (Ньютон)
static int isqrt32(int n)
{
    if (n <= 0) return 0;
    int x = n, y = (x + 1) >> 1;
    while (y < x) { x = y; y = (x + n / x) >> 1; }
    return x;
}

// ============================================================
// ГПСЧ xorshift32
// ============================================================
static uint32_t g_rng = 1;
static uint32_t rnd(void)
{
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x ? x : 0x9E3779B9u;
    return x;
}
static int rnd_range(int lo, int hi)   // [lo, hi]
{
    if (hi <= lo) return lo;
    return lo + (int)(rnd() % (uint32_t)(hi - lo + 1));
}

// ============================================================
// Геометрия экрана и карты
// ============================================================
static uint32_t g_cols, g_rows, g_cell_w, g_cell_h;
static int g_sw, g_sh;                 // поле рисования = площадь консоли
static int g_mx, g_my, g_mw, g_mh;     // область карты

//Буфер фона карты: авторитетная копия (суша+сетка+следы+воронки).
//Стирание = blit под-прямоугольника из него, поэтому фон всегда точен.
//Пиксели хранятся в НАТИВНОМ формате текущего видеорежима (см. ниже)
static uint8_t *g_bg = 0;
static int g_bg_w = 0, g_bg_h = 0;

#define TRAIL_N    64                  // точек в полилинии траектории
#define SEG_SUB    1024                // микро-шагов на сегмент
#define TRAIL_TOTAL ((TRAIL_N - 1) * SEG_SUB)

#define BLIT_TMP_W 72
#define BLIT_TMP_H 72
static uint8_t *g_blit_tmp = 0;        // из той же кучи (см. main)

// ============================================================
// Формат пикселей текущего видеорежима — как в gputest.
// fill/line/строки принимают 0x00RRGGBB и пакует их само ядро,
// а BLIT ждет буфер УЖЕ в формате текущего bpp (строки без padding).
// Буферы держим в нативном формате режима и пакуем сами,
// иначе на режимах 15/16/24 bpp blit разваливается в мусор.
// ============================================================
static u_gr_mode_info_t g_mode;
static int g_bpp_bytes = 4;            // байт на пиксель текущего режима
static int g_blit_ok = 1;              // bpp < 16: паковать нечего, рисуем заливками

static uint32_t scale8(uint32_t v, uint32_t len)
{
    if (len == 0) return 0;
    if (len >= 8) return v & 0xFF;
    return (((v & 0xFF) * ((1u << len) - 1)) + 127) / 255;
}

static uint32_t unscale8(uint32_t v, uint32_t len)
{
    if (len == 0) return 0;
    uint32_t max = (1u << len) - 1;
    return (((v & max) * 255) + max / 2) / max;
}

//0x00RRGGBB -> пиксель формата текущего режима (зеркало gr_pack_color ядра)
static uint32_t pack_color(uint32_t rgb)
{
    if (g_mode.bpp >= 24) return rgb;
    uint32_t r = (rgb >> 16) & 0xFF;
    uint32_t g = (rgb >> 8)  & 0xFF;
    uint32_t b =  rgb        & 0xFF;
    return (scale8(r, g_mode.red.length)   << g_mode.red.offset)
           | (scale8(g, g_mode.green.length) << g_mode.green.offset)
           | (scale8(b, g_mode.blue.length)  << g_mode.blue.offset);
}

//пиксель формата режима -> 0x00RRGGBB (зеркало gr_unpack_color ядра);
//для дегенеративных bpp < 16 отдаем индекс палитры как есть
static uint32_t unpack_color(uint32_t packed)
{
    if (g_mode.bpp >= 24) return packed;
    if (g_mode.bpp < 16) return packed & 0xFF;
    uint32_t r = unscale8(packed >> g_mode.red.offset,   g_mode.red.length);
    uint32_t g = unscale8(packed >> g_mode.green.offset, g_mode.green.length);
    uint32_t b = unscale8(packed >> g_mode.blue.offset,  g_mode.blue.length);
    return (r << 16) | (g << 8) | b;
}

//запись/чтение одного пикселя в формате режима (выравнивать не полагаемся)
static void px_store(uint8_t *p, uint32_t packed)
{
    switch (g_mode.bpp)
    {
    case 32:
        *(uint32_t *)p = packed;
        break;
    case 24:
        p[0] =  packed        & 0xFF;
        p[1] = (packed >> 8)  & 0xFF;
        p[2] = (packed >> 16) & 0xFF;
        break;
    case 8:
        *p = (uint8_t)(packed & 0xFF);
        break;
    default:                          //15/16
        *(uint16_t *)p = (uint16_t)packed;
        break;
    }
}

static uint32_t px_load(const uint8_t *p)
{
    switch (g_mode.bpp)
    {
    case 32: return *(const uint32_t *)p;
    case 24: return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    case 8:  return *p;
    default: return *(const uint16_t *)p;   //15/16
    }
}

//кеш последнего пакованного цвета: палитра повторяется массово
static uint32_t g_pack_rgb = 0xFFFFFFFFu, g_pack_val = 0;
static uint32_t pack_cached(uint32_t rgb)
{
    if (rgb != g_pack_rgb)
    {
        g_pack_rgb = rgb;
        g_pack_val = pack_color(rgb);
    }
    return g_pack_val;
}

// ============================================================
// Примитивы графического слоя (клип — в поле консоли)
// ============================================================
static void gr_fill(int x, int y, int w, int h, uint32_t color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_sw) w = g_sw - x;
    if (y + h > g_sh) h = g_sh - y;
    if (w <= 0 || h <= 0) return;
    int32_t p[6] = { x, y, w, h, (int32_t)color, 0 };
    u_gr_prim(GR_PRIM_FILL_RECT, p);
}

//адрес пикселя (x,y) в буфере фона; координаты — ОТНОСИТЕЛЬНО КАРТЫ
static uint8_t *bg_at(int x, int y)
{
    return g_bg + ((uint32_t)y * (uint32_t)g_bg_w + (uint32_t)x) * (uint32_t)g_bpp_bytes;
}

//Точный blit под-прямоугольника фона карты на экран.
//Координаты — ОТНОСИТЕЛЬНО КАРТЫ (row 0 = верх карты), не экрана!
static void bg_blit(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_mw) w = g_mw - x;
    if (y + h > g_mh) h = g_mh - y;
    if (w <= 0 || h <= 0) return;
    if (!g_blit_ok || w > BLIT_TMP_W || h > BLIT_TMP_H) {
        //резервный путь: построчно цветами фона (пакует само ядро)
        for (int r = 0; r < h; r++)
            for (int cx = 0; cx < w; cx++)
                gr_fill(g_mx + x + cx, g_my + y + r, 1, 1,
                        unpack_color(px_load(bg_at(x + cx, y + r))));
        return;
    }
    for (int r = 0; r < h; r++)
        d_memcpy(g_blit_tmp + (uint32_t)r * w * g_bpp_bytes,
                 bg_at(x, y + r), (uint32_t)w * g_bpp_bytes);
    int32_t p[6] = { g_mx + x, g_my + y, w, h, (int32_t)(uintptr_t)g_blit_tmp, 0 };
    u_gr_prim(GR_PRIM_BLIT, p);
}

//Прямая запись пикселя в фон (не трогает экран). Цвет — 0x00RRGGBB, пакуем тут.
//Координаты — ОТНОСИТЕЛЬНО КАРТЫ (row 0 = верх карты), не экрана!
static void bg_px(int x, int y, uint32_t c)
{
    if (x < 0 || y < 0 || x >= g_mw || y >= g_mh) return;
    px_store(bg_at(x, y), pack_cached(c));
}

//Записать пиксель в фон И вывести на экран (выжигание следа/воронки).
//Координаты — ЭКРАННЫЕ (как у ракет/взрывов), внутри переводятся в карту.
static void burn_px(int x, int y, uint32_t c)
{
    int bx = x - g_mx, by = y - g_my;
    if (bx < 0 || by < 0 || bx >= g_mw || by >= g_mh) return;
    px_store(bg_at(bx, by), pack_cached(c));
    gr_fill(x, y, 1, 1, c);
}

static void draw_text(int x, int y, const char *s, uint32_t color)
{
    u_draw_string((uint32_t)x, (uint32_t)y, s, color);
}

// ============================================================
// Континенты: векторные контуры (lon/lat в десятых долях градуса)
// ============================================================
static const int16_t PC_NA[] = {
    -1680,660, -1660,610, -1580,570, -1520,590, -1410,600, -1350,570,
    -1300,530, -1250,480, -1240,420, -1210,350, -1170,320, -1100,260,
    -1060,220,  -970,180,  -930,160,  -900,170,  -870,130,  -830,100,
     -800, 90,  -820,120,  -870,170,  -900,210,  -860,210,  -840,230,
     -810,250,  -800,270,  -790,310,  -760,340,  -740,380,  -700,410,
     -660,440,  -630,460,  -580,500,  -560,540,  -600,580,  -640,600,
     -700,620,  -770,620,  -820,660,  -860,680,  -920,680, -1000,700,
    -1080,700, -1180,700, -1280,690, -1400,700, -1520,700, -1600,700,
    -1680,660
};
static const int16_t PC_GL[] = {
    -580,760, -520,700, -450,600, -420,600, -400,650, -320,680,
    -220,700, -180,760, -220,810, -320,820, -450,830, -550,820,
    -600,790, -580,760
};
static const int16_t PC_SA[] = {
     -780, 80,  -720,110,  -650,100,  -600, 80,  -550, 60,  -500, 40,
     -440,-20,  -380,-60,  -350,-90,  -370,-140, -400,-200, -450,-240,
     -480,-280, -530,-330, -580,-380, -620,-420, -650,-470, -680,-520,
     -680,-550, -720,-540, -740,-480, -740,-400, -720,-320, -700,-240,
     -700,-180, -760,-140, -800, -80, -800, -20,  -780, 20,  -780, 80
};
static const int16_t PC_AF[] = {
     -150,320,  -100,340,   -50,350,     0,360,    80,370,   110,370,
      190,320,   250,320,   320,310,    340,280,   350,240,   370,180,
      400,150,   430,110,   480,110,    510,100,   460, 40,   420,  0,
      400,-50,   380,-120,  360,-180,   340,-240,  320,-290,  270,-330,
      220,-340,  170,-330,   140,-260,   130,-180,  120,-100,   90,-20,
       80, 30,    40, 60,   -20, 50,    -80, 40,  -130, 70,  -160,110,
     -170,150,  -160,200,  -150,260,   -150,320
};
static const int16_t PC_MD[] = { 440,-120, 480,-140, 500,-180, 470,-240, 440,-260, 430,-200, 440,-120 };
static const int16_t PC_EU[] = {
     -90,370,  -90,430,   -20,440,   -10,460,   -40,480,   -20,490,
      20,510,   60,530,    80,570,    50,580,    50,620,   120,650,
     160,680,  220,700,   280,710,   350,690,   400,670,   450,680,
     550,690,  650,690,   720,680,   750,720,   800,740,   900,760,
    1000,770, 1100,760,  1200,730,  1300,720,  1400,720,  1500,700,
    1600,690, 1700,680,  1780,660,  1700,600,  1630,590,  1560,510,
    1530,590, 1420,540,  1380,480,  1300,420,  1280,380,  1260,340,
    1220,380, 1200,340,  1210,300,  1180,240,  1100,200,  1080,160,
    1050,100, 1030, 70,  1000, 60,   980, 80,   960,160,   940,180,
     900,220,  880,210,   860,200,   840,170,   800,120,   770, 80,
     730,150,  700,200,   660,250,   620,250,   570,260,   525,280,
     480,300,  445,290,   420,190,   390,210,   350,280,   340,310,
     360,350,  300,360,   270,370,   260,400,   290,410,   240,400,
     230,380,  200,400,   190,420,   150,440,   120,450,   140,420,
     160,385,  150,400,   135,435,   110,445,    80,440,    30,420,
       0,400,  -10,370,   -90,370
};
static const int16_t PC_BR[] = { -40,500, -50,530, -60,560, -40,580, -20,580, 0,540, 10,520, -40,500 };
static const int16_t PC_IR[] = { -100,520, -100,540, -80,550, -60,540, -80,515, -100,520 };
static const int16_t PC_JP[] = {
    1300,310, 1340,340, 1380,360, 1400,390, 1420,430, 1450,440,
    1430,410, 1390,370, 1350,340, 1320,320, 1300,310
};
static const int16_t PC_AU[] = {
    1140,-220, 1140,-260, 1160,-320, 1190,-340, 1240,-330, 1290,-320,
    1320,-320, 1360,-350, 1380,-350, 1400,-380, 1450,-380, 1500,-370,
    1530,-320, 1530,-280, 1510,-240, 1480,-200, 1450,-160, 1420,-130,
    1380,-150, 1360,-120, 1320,-110, 1280,-140, 1240,-160, 1200,-190,
    1140,-220
};
static const int16_t PC_NZ1[] = { 1730,-350, 1750,-370, 1780,-380, 1760,-400, 1730,-390, 1730,-350 };
static const int16_t PC_NZ2[] = { 1680,-440, 1720,-420, 1740,-410, 1720,-460, 1680,-460, 1680,-440 };
static const int16_t PC_AN[] = {
    -1800,-680, -1600,-740, -1300,-740, -1000,-720,  -800,-700,  -600,-660,
     -580,-640,  -560,-660,  -500,-700,  -300,-710,     0,-690,   200,-700,
      450,-670,   700,-680,   900,-660,  1100,-660,  1300,-660,  1500,-700,
     1650,-750,  1800,-740,  1800,-900, -1800,-900,  -1800,-680
};
static const int16_t PC_SU[] = { 950,50, 1000,20, 1040,-30, 1020,-60, 980,0, 950,50 };
static const int16_t PC_BO[] = { 1090,20, 1130,40, 1170,0, 1150,-40, 1100,-20, 1090,20 };
static const int16_t PC_NG[] = { 1310,-10, 1360,-20, 1410,-30, 1460,-60, 1430,-80, 1380,-70, 1320,-40, 1310,-10 };
static const int16_t PC_IC[] = { -220,650, -180,660, -140,650, -180,630, -220,650 };

#define POLY(a) { a, (int)(sizeof(a) / sizeof(int16_t) / 2) }
typedef struct { const int16_t *pts; int n; } poly_t;
static const poly_t POLYS[] = {
    POLY(PC_NA), POLY(PC_GL), POLY(PC_SA), POLY(PC_AF),
    POLY(PC_MD), POLY(PC_EU), POLY(PC_BR), POLY(PC_IR),
    POLY(PC_JP), POLY(PC_AU), POLY(PC_NZ1), POLY(PC_NZ2),
    POLY(PC_AN), POLY(PC_SU), POLY(PC_BO), POLY(PC_NG),
    POLY(PC_IC)
};
#define POLY_N (int)(sizeof(POLYS) / sizeof(POLYS[0]))

static int lon_to_x(int lon10)
{
    return g_mx + (lon10 + 1800) * g_mw / 3600;
}
static int lat_to_y(int lat10)
{
    return g_my + (900 - lat10) * g_mh / 1800;
}

// ============================================================
// Стартовые позиции (в десятых долях градуса)
// ============================================================
static const int BASES_RU[][2] = {
    { 375, 555 }, { 630, 560 }, { 880, 565 }, { 1050, 570 },
    { 1300, 620 }, { 1580, 590 }
};
static const int BASES_US[][2] = {
    { -1230, 410 }, { -1190, 370 }, { -1040, 410 }, { -1010, 350 },
    { -960, 380 }, { -800, 340 }
};
static const int BASES_EU[][2] = {
    {   -5, 515 }, {   24, 489 }, {  134, 525 },
    {  -37, 404 }, {  210, 522 }, {  125, 419 }
};
#define BASES_RU_N (int)(sizeof(BASES_RU) / sizeof(BASES_RU[0]))
#define BASES_US_N (int)(sizeof(BASES_US) / sizeof(BASES_US[0]))
#define BASES_EU_N (int)(sizeof(BASES_EU) / sizeof(BASES_EU[0]))

// ============================================================
// Сущности
// ============================================================
enum { MS_WAIT = 0, MS_FLY = 1, MS_HIT = 2, MS_DOWN = 3 };
enum { TGT_RU = 0, TGT_US = 1, TGT_EU = 2 };    // чья территория у цели
enum { WV_FIRST = 1, WV_PERIM = 2, WV_SECOND = 3, WV_RESP = 4 };  // волна

typedef struct {
    int state;          // MS_*
    int side;           // 0 = РФ, 1 = США, 2 = Европа
    int wave;           // WV_*
    int tgt_side;       // TGT_*: куда летит
    int is_abm;
    int target;         // для противоракеты: индекс цели
    int launch_at;      // тик запуска
    int born;           // тик фактического старта
    int sx, sy, tx, ty; // старт и цель (px экрана)
    int px[TRAIL_N], py[TRAIL_N];
    int prog, speed;    // микро-прогресс и скорость (за тик)
    int cx, cy;         // последняя нарисованная точка (-1 = не рисовали)
    // противоракета: прямая линия, 1024 микро-шагов
    int abm_sx, abm_sy, abm_tx, abm_ty;
    int abm_prog, abm_speed;
    int abm_bx, abm_by; // последняя точка выжженного следа
    int trail_i;        // счетчик выжигания следа ракеты
} ms_t;

enum { BOOM_LAUNCH = 0, BOOM_IMPACT = 1, BOOM_INTERCEPT = 2 };

typedef struct {
    int active, kind;
    int x, y;
    int r, r_max;       // текущий и максимальный радиус
    int r_drawn;        // радиус прошлого кадра (для стирания)
    int age, life;      // тики
} boom_t;

typedef struct {
    int active;
    char text[96];      // самая длинная строка — 82 байта, 64 не хватало (хвост обрезался)
    int x, y, w;
    int die;
} msg_t;

static ms_t   g_ms[DSCR_MAX_MISSILES];
static int    g_ms_n = 0;
static boom_t g_boom[DSCR_MAX_BOOMS];
static msg_t  g_msg[DSCR_MAX_MSGS];

static int g_targets_in_air, g_intercepted, g_struck;
static int g_wave_running = 0;
static int g_aftermath_start = 0;
static uint32_t g_now = 0;
static int g_wave1_ru_total = 0;      // ракет РФ в первом обмене
static int g_perimeter_launched = 0;  // «Периметр» уже стартовал
static int g_second_msg_done = 0;     // надпись повторного удара показана
static int g_us_msg_done = 0;         // надпись ответа США показана

//Цвет траектории/маркера ракеты по стороне и роли
static uint32_t traj_color(const ms_t *m)
{
    if (m->wave == WV_PERIM) return COL_PERIM;
    if (m->side == 0) return COL_TRAJ_RU;
    if (m->side == 1) return COL_TRAJ_US;
    return COL_TRAJ_EU;
}

// ============================================================
// Фон: сетка, континенты, рамка, метки позиций
// ============================================================
//Залить весь буфер фона одним цветом (0x00RRGGBB)
static void bg_fill_all(uint32_t rgb)
{
    uint32_t packed = pack_cached(rgb);
    uint32_t total = (uint32_t)g_bg_w * (uint32_t)g_bg_h;
    switch (g_mode.bpp)
    {
    case 32:
        d_memset32((uint32_t *)g_bg, packed, (int)total);
        break;
    case 24:
        for (uint32_t i = 0; i < total; i++)
            px_store(g_bg + i * 3, packed);
        break;
    case 8:
    {
        uint8_t v = (uint8_t)(packed & 0xFF);
        uint8_t *p = g_bg;
        while (total--) *p++ = v;
        break;
    }
    default:                              //15/16
    {
        uint16_t *p = (uint16_t *)g_bg;
        while (total--) *p++ = (uint16_t)packed;
        break;
    }
    }
}

static void rasterize_map(void)
{
    bg_fill_all(COL_BG);

    //Координатная сетка (под сушей): шаг 30 градусов
    uint32_t grid_p = pack_cached(COL_GRID);
    int step_x = g_mw / 12;
    int step_y = g_mh / 6;
    for (int i = 0; i <= 12; i++) {
        int x = i * step_x;
        if (x >= g_mw) x = g_mw - 1;
        for (int y = 0; y < g_mh; y++) px_store(bg_at(x, y), grid_p);
    }
    for (int i = 0; i <= 6; i++) {
        int y = i * step_y;
        if (y >= g_mh) y = g_mh - 1;
        uint8_t *row = bg_at(0, y);
        for (int x = 0; x < g_mw; x++)
            px_store(row + (uint32_t)x * g_bpp_bytes, grid_p);
    }

    //Суша: сканлайн-заливка + береговая линия (Брезенхэм)
    uint32_t land_p = pack_cached(COL_LAND);
    static int xs[96];
    for (int p = 0; p < POLY_N; p++) {
        const poly_t *pl = &POLYS[p];
        const int16_t *pts = pl->pts;
        int n = pl->n;

        for (int r = 0; r < g_mh; r++) {
            int wy = g_my + r;
            int nx = 0;
            for (int i = 0; i < n; i++) {
                int x1 = lon_to_x(pts[2 * i]);
                int y1 = lat_to_y(pts[2 * i + 1]);
                int x2 = lon_to_x(pts[2 * ((i + 1) % n)]);
                int y2 = lat_to_y(pts[2 * ((i + 1) % n) + 1]);
                if ((y1 <= wy && y2 > wy) || (y2 <= wy && y1 > wy)) {
                    int cx = x1 + (x2 - x1) * (wy - y1) / (y2 - y1);
                    if (nx < 96) xs[nx++] = cx;
                }
            }
            if (nx < 2) continue;
            for (int i = 1; i < nx; i++) {          // сортировка вставками
                int v = xs[i], j = i - 1;
                while (j >= 0 && xs[j] > v) { xs[j + 1] = xs[j]; j--; }
                xs[j + 1] = v;
            }
            uint8_t *row = bg_at(0, r);
            for (int i = 0; i + 1 < nx; i += 2) {
                int a = xs[i] - g_mx, b = xs[i + 1] - g_mx;
                if (a < 0) a = 0;
                if (b > g_mw) b = g_mw;
                for (int x = a; x < b; x++)
                    px_store(row + (uint32_t)x * g_bpp_bytes, land_p);
            }
        }

        //Берега
        for (int i = 0; i < n; i++) {
            int x0 = lon_to_x(pts[2 * i]) - g_mx;
            int y0 = lat_to_y(pts[2 * i + 1]) - g_my;
            int x1 = lon_to_x(pts[2 * ((i + 1) % n)]) - g_mx;
            int y1 = lat_to_y(pts[2 * ((i + 1) % n) + 1]) - g_my;
            int dx = x1 > x0 ? x1 - x0 : x0 - x1;
            int dy = y1 > y0 ? y1 - y0 : y0 - y1;
            int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
            int err = dx - dy, x = x0, y = y0;
            for (;;) {
                bg_px(x, y, COL_LAND_EDGE);
                if (x == x1 && y == y1) break;
                int e2 = err * 2;                // не сдвиг: err бывает отрицательным
                if (e2 > -dy) { err -= dy; x += sx; }
                if (e2 <  dx) { err += dx; y += sy; }
            }
        }
    }

    //Рамка карты
    for (int x = 0; x < g_mw; x++) {
        bg_px(x, 0, COL_FRAME);
        bg_px(x, g_mh - 1, COL_FRAME);
    }
    for (int y = 0; y < g_mh; y++) {
        bg_px(0, y, COL_FRAME);
        bg_px(g_mw - 1, y, COL_FRAME);
    }

    //Метки стартовых позиций (квадраты 5x5)
    for (int i = 0; i < BASES_RU_N + BASES_US_N; i++) {
        const int *base = (i < BASES_RU_N) ? BASES_RU[i] : BASES_US[i - BASES_RU_N];
        int bx = lon_to_x(base[0]) - g_mx, by = lat_to_y(base[1]) - g_my;
        for (int d = -2; d <= 2; d++) {
            bg_px(bx + d, by - 2, COL_FRAME);
            bg_px(bx + d, by + 2, COL_FRAME);
            bg_px(bx - 2, by + d, COL_FRAME);
            bg_px(bx + 2, by + d, COL_FRAME);
        }
    }
}

// ============================================================
// Воронка (выжигается в фон — до конца цикла). Координаты экранные.
// ============================================================
static void burn_crater(int x, int y)
{
    int cx = x - g_mx, cy = y - g_my;          // в систему координат карты
    int cr = rnd_range(8, 13);
    for (int dy = -cr; dy <= cr; dy++) {
        int hw = isqrt32(cr * cr - dy * dy);
        if (hw <= 0) continue;
        int jw = hw * (70 + (int)(rnd() % 31)) / 100;   // рваные края
        int yy = cy + dy;
        for (int dx = -jw; dx <= jw; dx++) bg_px(cx + dx, yy, COL_CRATER);
        bg_px(cx - jw - 1, yy, COL_CRATER_RIM);         // кайма
        bg_px(cx + jw + 1, yy, COL_CRATER_RIM);
    }
    int box = cr + 3;
    bg_blit(cx - box, cy - box, box * 2, box * 2);      // одна точная вставка
}

// ============================================================
// Круговые кольца (отрезки по строкам — без дырок)
// ============================================================
static void draw_ring(int cx, int cy, int r, uint32_t color)
{
    if (r < 1) r = 1;
    for (int dy = -r; dy <= r; dy++) {
        int hw = isqrt32(r * r - dy * dy);
        if (hw < 1) continue;
        int yy = cy + dy;
        gr_fill(cx - hw, yy, 2, 1, color);
        gr_fill(cx + hw - 1, yy, 2, 1, color);
    }
}

static void boom_start(int kind, int x, int y)
{
    for (int i = 0; i < DSCR_MAX_BOOMS; i++) {
        boom_t *b = &g_boom[i];
        if (b->active) continue;
        b->active = 1;
        b->kind = kind;
        b->x = x; b->y = y;
        b->r = 1; b->r_drawn = 0;
        b->age = 0;
        if (kind == BOOM_LAUNCH)        { b->r_max = 4;  b->life = 12; }
        else if (kind == BOOM_IMPACT)   { b->r_max = 14; b->life = 36; burn_crater(x, y); }
        else                            { b->r_max = 9;  b->life = 26; }
        return;
    }
}

static void boom_erase(boom_t *b)
{
    int r = b->r_drawn + 3;
    //b->x/b->y — экранные координаты; bg_blit ждет координаты карты
    bg_blit(b->x - r - g_mx, b->y - r - g_my, r * 2 + 1, r * 2 + 1);
    b->r_drawn = 0;
}

static void boom_draw(boom_t *b)
{
    b->r_drawn = b->r;
    if (b->age < 4) gr_fill(b->x - 3, b->y - 3, 7, 7, COL_FLASH);
    else draw_ring(b->x, b->y, b->r, COL_RING);
    if (b->kind == BOOM_IMPACT && b->r > 3)
        draw_ring(b->x, b->y, b->r * 2 / 3, COL_FLASH);
}

// ============================================================
// Надписи (вне карты: верхняя и нижняя полосы)
// ============================================================
//Пересекается ли новая надпись (полоса y, диапазон x..x+w) с уже активными?
//Надписи одной полосы живут на одной строке, поэтому сравниваем только по x.
static int msg_overlaps(int y, int x, int w)
{
    for (int i = 0; i < DSCR_MAX_MSGS; i++) {
        const msg_t *m = &g_msg[i];
        if (!m->active || m->y != y) continue;
        if (x < m->x + m->w + 8 && m->x < x + w + 8) return 1;
    }
    return 0;
}

static void msg_spawn(const char *text, int y, uint32_t color)
{
    int cp = utf8_cps(text);
    int w = cp * (int)g_cell_w;
    int x_min = 4;
    //в нижней полосе ПОСЛЕ цикла не заезжаем на зону обратного отсчета
    //(сама зона отсчета: x 4 .. cell_w*30+12)
    if (y >= g_my + g_mh && !g_wave_running)
        x_min = (int)g_cell_w * 30 + 20;
    int x_max = g_sw - w - 8;
    if (x_max < x_min) return;              // строка шире полосы — не рисуем вовсе
    for (int attempt = 0; attempt < 16; attempt++) {
        int x = rnd_range(x_min, x_max);
        if (msg_overlaps(y, x, w)) continue;  // ищем свободное место
        for (int i = 0; i < DSCR_MAX_MSGS; i++) {
            msg_t *m = &g_msg[i];
            if (m->active) continue;
            int i2 = 0;
            while (text[i2] && i2 < (int)sizeof(m->text) - 1) { m->text[i2] = text[i2]; i2++; }
            m->text[i2] = 0;
            m->x = x; m->y = y; m->w = w;
            m->die = (int)g_now + DSCR_MSG_LIFETIME_TICKS;
            m->active = 1;
            draw_text(m->x, m->y, m->text, color);
            return;
        }
        return;                               // свободных слотов нет
    }
    //все попытки попали на занятые места — надпись пропускаем,
    //перекрывать чужой текст нельзя
}

static void msg_erase(msg_t *m)
{
    gr_fill(m->x - 2, m->y - 2, m->w + 4, (int)g_cell_h + 4, COL_BG);
    m->active = 0;
}

static void msg_random_flight(void)
{
    static const char *pool[] = {
        "Опасность",
        "Запуск подтвержден",
        "Обнаружены множественные цели",
        "Выход на цель",
        "Пуск противоракеты",
        "Тревога. Код красный",
        "Геофизический всплеск",
        "ЭМИ в регионе цели",
        "Потеря сигнала от объекта",
        "Фиксация старта. Сектор 7"
    };
    const char *t = pool[rnd() % (sizeof(pool) / sizeof(pool[0]))];
    int y_top = (int)g_cell_h + 6;
    int y_bot = g_my + g_mh + 6;
    int ok_top = (y_top + (int)g_cell_h <= g_my);   // верхняя полоса не залезает на карту
    int ok_bot = (y_bot + (int)g_cell_h <= g_sh);
    int y;
    if ((rnd() % 100) < 45 && ok_top) y = y_top;
    else if (ok_bot)                  y = y_bot;
    else if (ok_top)                  y = y_top;
    else return;                                    // рисовать некуда — пропускаем
    msg_spawn(t, y, (rnd() % 100) < 60 ? COL_ALERT : COL_TEXT);
}

// ============================================================
// Табло (верхняя строка, красные «светодиоды»)
// ============================================================
static void led_draw(void)
{
    //худшая строка (с «/// ПЕРИМЕТР») занимает 116 байт вместе с NUL;
    //buf[96] переполнялся ровно в момент пуска «Периметра» и затирал
    //фрейм вызывающего кода — мусорный указатель и Page Fault в Ring 3
    char buf[160];
    gr_fill(2, 2, g_sw - 4, (int)g_cell_h + 2, COL_BG);
    static const char *p1 = "ЦЕЛЕЙ:";
    static const char *p2 = "  ПЕРЕХВАЧЕНО:";
    static const char *p3 = "  ПОРАЖЕНО:";
    const char *p4 = g_perimeter_launched ?
        "   /// СПРН-Д АКТИВЕН /// ПЕРИМЕТР" :
        "   /// СПРН-Д АКТИВЕН";
    int k = 0, v;
    const char *s = p1;
    while (*s) buf[k++] = *s++;
    v = g_targets_in_air;
    buf[k++] = (char)('0' + (v / 10) % 10);
    buf[k++] = (char)('0' + v % 10);
    s = p2;
    while (*s) buf[k++] = *s++;
    v = g_intercepted;
    buf[k++] = (char)('0' + (v / 10) % 10);
    buf[k++] = (char)('0' + v % 10);
    s = p3;
    while (*s) buf[k++] = *s++;
    v = g_struck;
    buf[k++] = (char)('0' + (v / 10) % 10);
    buf[k++] = (char)('0' + v % 10);
    s = p4;
    while (*s) buf[k++] = *s++;
    buf[k] = 0;
    draw_text(4, 4, buf, COL_LED);
}

// ============================================================
// Ракеты
// ============================================================
static void missile_place(ms_t *m)
{
    //позиция запуска: у своей базы + случайный сдвиг
    const int (*base)[2];
    int nb;
    if (m->side == 0)      { base = BASES_RU; nb = BASES_RU_N; }
    else if (m->side == 1) { base = BASES_US; nb = BASES_US_N; }
    else                   { base = BASES_EU; nb = BASES_EU_N; }
    const int *bp = base[rnd() % nb];
    int lon = bp[0] + rnd_range(-40, 40);
    int lat = bp[1] + rnd_range(-30, 30);
    m->sx = lon_to_x(lon);
    m->sy = lat_to_y(lat);

    //цель: случайная точка на территории жертвы
    int lon_t, lat_t;
    if      (m->tgt_side == TGT_US) { lon_t = rnd_range(-1230, -740); lat_t = rnd_range(290, 470); }
    else if (m->tgt_side == TGT_EU) { lon_t = rnd_range(-120, 260);   lat_t = rnd_range(370, 610); }
    else if ((int)(rnd() % 100) < DSCR_RU_TGT_WEST_PERCENT) {
        //удары по РФ в основном приходятся на западную (европейскую) часть
        lon_t = rnd_range(320, 620);    lat_t = rnd_range(520, 670);
    } else {
        lon_t = rnd_range(620, 1600);   lat_t = rnd_range(520, 700);
    }
    m->tx = lon_to_x(lon_t);
    m->ty = lat_to_y(lat_t);
}

//Квадратичная дуга (Де Кастельжо, чистые целые): старт -> вершина -> цель
//loft != 0: прижать вершину дуги к верхней кромке карты (полет «Периметра»)
static void missile_path_ex(ms_t *m, int loft)
{
    int ctrl_x = (m->sx + m->tx) / 2;
    int arc = (15 + (int)(rnd() % 16)) * g_mh / 100;
    int ctrl_y = (m->sy + m->ty) / 2 - arc;
    if (loft) ctrl_y = (4 * (g_my + 6) - m->sy - m->ty) / 2;
    if (ctrl_y < g_my + 4) ctrl_y = g_my + 4;
    int n = TRAIL_N - 1;
    for (int i = 0; i <= n; i++) {
        int l0x = m->sx + (ctrl_x - m->sx) * i / n;
        int l0y = m->sy + (ctrl_y - m->sy) * i / n;
        int l1x = ctrl_x + (m->tx - ctrl_x) * i / n;
        int l1y = ctrl_y + (m->ty - ctrl_y) * i / n;
        m->px[i] = l0x + (l1x - l0x) * i / n;
        m->py[i] = l0y + (l1y - l0y) * i / n;
    }
}

static void missile_path(ms_t *m)
{
    missile_path_ex(m, 0);
}

static void missile_pos(const ms_t *m, int prog, int *ox, int *oy)
{
    int seg = prog / SEG_SUB;
    int frac = prog % SEG_SUB;
    if (seg >= TRAIL_N - 1) { seg = TRAIL_N - 2; frac = SEG_SUB - 1; }
    *ox = m->px[seg] + (m->px[seg + 1] - m->px[seg]) * frac / SEG_SUB;
    *oy = m->py[seg] + (m->py[seg + 1] - m->py[seg]) * frac / SEG_SUB;
}

static void spawn_wave(void)
{
    g_ms_n = 0;
    for (int i = 0; i < DSCR_MAX_BOOMS; i++) g_boom[i].active = 0;
    for (int i = 0; i < DSCR_MAX_MSGS; i++)
        if (g_msg[i].active) msg_erase(&g_msg[i]);   // стереть надпись С ЭКРАНА,
                                                     // а не только снять флаг
    g_targets_in_air = 0;
    g_intercepted = 0;
    g_struck = 0;

    rasterize_map();                            // фон заново (следы/воронки стерты)
    if (g_blit_ok) {
        int32_t p[6] = { g_mx, g_my, g_mw, g_mh, (int32_t)(uintptr_t)g_bg, 0 };
        u_gr_prim(GR_PRIM_BLIT, p);             // карта целиком — один blit
    } else {
        bg_blit(0, 0, g_mw, g_mh);              // bpp < 16: резервный построчный путь
    }

    led_draw();

    uint32_t wave_start = g_now + 60;
    int id = 0;
    g_wave1_ru_total = 0;
    //РФ: первый обмен, цели — США и Европа
    for (int i = 0; i < DSCR_MISSILES_RU && id < DSCR_MAX_MISSILES; i++, id++) {
        ms_t *m = &g_ms[id];
        m->state = MS_WAIT; m->side = 0; m->is_abm = 0; m->wave = WV_FIRST;
        m->tgt_side = ((rnd() % 100) < DSCR_RU_TO_EU_PERCENT) ? TGT_EU : TGT_US;
        m->launch_at = (int)wave_start + (int)(rnd() % DSCR_LAUNCH_SPREAD_TICKS);
        m->cx = -1; m->abm_bx = -1; m->trail_i = 0;
        m->target = -1;
        g_wave1_ru_total++;
    }
    //США
    for (int i = 0; i < DSCR_MISSILES_US && id < DSCR_MAX_MISSILES; i++, id++) {
        ms_t *m = &g_ms[id];
        m->state = MS_WAIT; m->side = 1; m->is_abm = 0; m->wave = WV_FIRST;
        m->tgt_side = TGT_RU;
        m->launch_at = (int)wave_start + (int)(rnd() % DSCR_LAUNCH_SPREAD_TICKS);
        m->cx = -1; m->abm_bx = -1; m->trail_i = 0;
        m->target = -1;
    }
    //Европа: 3-5 пусков по РФ
    int n_eu = DSCR_MISSILES_EU_MIN +
               (int)(rnd() % (uint32_t)(DSCR_MISSILES_EU_MAX - DSCR_MISSILES_EU_MIN + 1));
    for (int i = 0; i < n_eu && id < DSCR_MAX_MISSILES; i++, id++) {
        ms_t *m = &g_ms[id];
        m->state = MS_WAIT; m->side = 2; m->is_abm = 0; m->wave = WV_FIRST;
        m->tgt_side = TGT_RU;
        m->launch_at = (int)wave_start + (int)(rnd() % DSCR_LAUNCH_SPREAD_TICKS);
        m->cx = -1; m->abm_bx = -1; m->trail_i = 0;
        m->target = -1;
    }
    g_ms_n = id;
    g_perimeter_launched = 0;
    g_second_msg_done = 0;
    g_us_msg_done = 0;
    g_wave_running = 1;
}

static void missile_launch(ms_t *m)
{
    m->state = MS_FLY;
    m->born = (int)g_now;
    missile_place(m);
    missile_path(m);
    int flight = DSCR_FLIGHT_MIN_TICKS + (int)(rnd() % DSCR_FLIGHT_VAR_TICKS);
    m->speed = TRAIL_TOTAL / flight;
    if (m->speed < 1) m->speed = 1;
    m->prog = 0;
    m->cx = -1;
    m->trail_i = 0;
    boom_start(BOOM_LAUNCH, m->sx, m->sy);
    g_targets_in_air++;

    //противоракета: расчет в момент старта ракеты.
    //Ответный залп США (WV_RESP) сопровождается противоракетами всегда
    int abm_p = (m->wave == WV_RESP) ? 100 : DSCR_ABM_PROB_PERCENT;
    if ((int)(rnd() % 100) < abm_p && g_ms_n < DSCR_MAX_MISSILES) {
        int meet_pct = rnd_range(50, 75);                       // доля пути цели
        int meet_tick = m->born + flight * meet_pct / 100;      // тик встречи
        //точка встречи — по дуге цели
        int mx_, my_;
        missile_pos(m, TRAIL_TOTAL * meet_pct / 100, &mx_, &my_);
        //противоракета стартует с базы стороны-жертвы
        const int (*dbarr)[2];
        int dn;
        if      (m->tgt_side == TGT_US) { dbarr = BASES_US; dn = BASES_US_N; }
        else if (m->tgt_side == TGT_EU) { dbarr = BASES_EU; dn = BASES_EU_N; }
        else                            { dbarr = BASES_RU; dn = BASES_RU_N; }
        const int *dbase = dbarr[rnd() % dn];
        ms_t *a = &g_ms[g_ms_n++];
        a->state = MS_WAIT;
        a->side = m->side;
        a->wave = 0;
        a->tgt_side = 0;
        a->is_abm = 1;
        a->target = (int)(m - g_ms);
        a->launch_at = m->born + rnd_range(10, 40);             // реакция ПВО
        a->cx = -1; a->abm_bx = -1; a->trail_i = 0;
        a->abm_sx = lon_to_x(dbase[0] + rnd_range(-40, 40));
        a->abm_sy = lat_to_y(dbase[1] + rnd_range(-30, 30));
        a->abm_tx = mx_;
        a->abm_ty = my_;
        int dur = meet_tick - a->launch_at;                     // лететь быстрее,
        if (dur < 60) dur = 60;                                 // чтобы успеть
        a->abm_speed = 1024 / dur;
        if (a->abm_speed < 1) a->abm_speed = 1;
        a->abm_prog = 0;
    }

    //текстовое сопровождение второго обмена
    if (m->wave == WV_SECOND && !g_second_msg_done) {
        g_second_msg_done = 1;
        msg_spawn("Повторный удар санкционирован", g_my + g_mh + 6, COL_ALERT);
    }
    if (m->wave == WV_RESP && !g_us_msg_done) {
        g_us_msg_done = 1;
        msg_spawn("Ответный залп США", g_my + g_mh + 6, COL_TEXT);
    }
    if ((rnd() % 100) < 55) msg_random_flight();
}

// ============================================================
// Система «Периметр»: багровый ретранслятор и повторный удар
// ============================================================
static void perimeter_launch(void)
{
    if (g_ms_n + 1 > DSCR_MAX_MISSILES) { g_perimeter_launched = 1; return; }
    g_perimeter_launched = 1;

    ms_t *m = &g_ms[g_ms_n++];
    m->state = MS_WAIT; m->side = 0; m->is_abm = 0; m->wave = WV_PERIM;
    m->tgt_side = TGT_RU;
    m->target = -1; m->cx = -1; m->abm_bx = -1; m->trail_i = 0;

    //старт — район Москвы, маршрут через всю РФ: запад -> Камчатка
    const int *bp = BASES_RU[0];               // подмосковная позиция
    m->sx = lon_to_x(bp[0] + rnd_range(-25, 25));
    m->sy = lat_to_y(bp[1] + rnd_range(-20, 20));
    m->tx = lon_to_x(1570 + rnd_range(-15, 15));   // Камчатка
    m->ty = lat_to_y(560 + rnd_range(-10, 10));

    m->state = MS_FLY;
    m->born = (int)g_now;
    m->prog = 0;
    m->speed = TRAIL_TOTAL / DSCR_PERIM_FLIGHT_TICKS;
    if (m->speed < 1) m->speed = 1;
    missile_path_ex(m, 1);                  // верхняя дуга через карту
    boom_start(BOOM_LAUNCH, m->sx, m->sy);
    led_draw();                             // табло сообщает: ПЕРИМЕТР

    msg_spawn("Система «Периметр» активирована", g_my + g_mh + 6, COL_ALERT);
    msg_spawn("Боевой сигнал ретранслируется", g_my + g_mh + 6, COL_TEXT);

    //повторный удар: ракеты РФ активируются по мере пролета ретранслятора
    int n = DSCR_SECOND_RU_MIN +
            (int)(rnd() % (uint32_t)(DSCR_SECOND_RU_MAX - DSCR_SECOND_RU_MIN + 1));
    int flight = TRAIL_TOTAL / m->speed;
    for (int i = 0; i < n && g_ms_n < DSCR_MAX_MISSILES; i++) {
        ms_t *s = &g_ms[g_ms_n++];
        s->state = MS_WAIT; s->side = 0; s->is_abm = 0; s->wave = WV_SECOND;
        s->tgt_side = TGT_US;
        s->launch_at = m->born + flight * (i + 1) / (n + 1);
        s->target = -1; s->cx = -1; s->abm_bx = -1; s->trail_i = 0;
    }
    //ответ США: с середины пролета «Периметра», с разбросом
    int n2 = DSCR_US_RESPONSE_MIN +
             (int)(rnd() % (uint32_t)(DSCR_US_RESPONSE_MAX - DSCR_US_RESPONSE_MIN + 1));
    for (int i = 0; i < n2 && g_ms_n < DSCR_MAX_MISSILES; i++) {
        ms_t *s = &g_ms[g_ms_n++];
        s->state = MS_WAIT; s->side = 1; s->is_abm = 0; s->wave = WV_RESP;
        s->tgt_side = TGT_RU;
        s->launch_at = m->born + flight / 2 +
                       (int)(rnd() % (uint32_t)(flight / 3 + 1));
        s->target = -1; s->cx = -1; s->abm_bx = -1; s->trail_i = 0;
    }
}

// ============================================================
// Кадр: стирание -> моделирование -> отрисовка (только грязные зоны)
// ============================================================
static void frame(int dt)
{
    //---- 1. Стирание прошлого кадра ----
    for (int i = 0; i < g_ms_n; i++) {
        ms_t *m = &g_ms[i];
        if (m->cx >= 0) {
            //cx/cy — экранные координаты; bg_blit ждет координаты карты
            //(9x9 накрывает и точку 3x3, и маркер «Периметра» 5x5)
            bg_blit(m->cx - 4 - g_mx, m->cy - 4 - g_my, 9, 9);
            m->cx = -1;
        }
    }
    for (int i = 0; i < DSCR_MAX_BOOMS; i++) {
        boom_t *b = &g_boom[i];
        if (b->active && b->r_drawn > 0) boom_erase(b);
    }

    //---- 2. Запуск отложенных ----
    for (int i = 0; i < g_ms_n; i++) {
        ms_t *m = &g_ms[i];
        if (m->state == MS_WAIT && (int)g_now >= m->launch_at) {
            if (m->is_abm) {
                //противоракета стартует, если ее цель еще летит
                if (m->target >= 0 && m->target < g_ms_n &&
                    g_ms[m->target].state == MS_FLY) {
                    m->state = MS_FLY;
                    m->born = (int)g_now;
                    m->abm_prog = 0;
                    boom_start(BOOM_LAUNCH, m->abm_sx, m->abm_sy);
                } else {
                    m->state = MS_DOWN;   // цель уже сбита/долетела
                }
            } else {
                missile_launch(m);
            }
        }
    }

    //---- 3. Движение ----
    for (int i = 0; i < g_ms_n; i++) {
        ms_t *m = &g_ms[i];
        if (m->state != MS_FLY || m->is_abm) continue;
        m->prog += m->speed * dt;
        if (m->prog >= TRAIL_TOTAL) {
            if (m->wave == WV_PERIM) {
                m->state = MS_DOWN;    // ретранслятор сошел с траектории
                msg_spawn("Ретрансляция боевого сигнала завершена",
                          g_my + g_mh + 6, COL_TEXT);
            } else {
                boom_start(BOOM_IMPACT, m->tx, m->ty);
                m->state = MS_HIT;
                g_targets_in_air--;
                g_struck++;
                if ((rnd() % 100) < 35) msg_spawn("Цель поражена", g_my + g_mh + 6, COL_ALERT);
            }
        }
    }
    for (int i = 0; i < g_ms_n; i++) {
        ms_t *a = &g_ms[i];
        if (a->state != MS_FLY || !a->is_abm) continue;
        a->abm_prog += a->abm_speed * dt;
        if (a->abm_prog >= 1024) a->abm_prog = 1024;
    }

    //---- 3.5 «Периметр»: первый обмен ракетами из РФ завершен ----
    if (!g_perimeter_launched && g_wave1_ru_total > 0) {
        int done = 0;
        for (int i = 0; i < g_ms_n; i++) {
            const ms_t *m = &g_ms[i];
            if (m->side == 0 && m->wave == WV_FIRST &&
                (m->state == MS_HIT || m->state == MS_DOWN)) done++;
        }
        if (done >= g_wave1_ru_total) perimeter_launch();
    }

    //---- 4. Перехват: сближение противоракеты с целью ----
    for (int i = 0; i < g_ms_n; i++) {
        ms_t *a = &g_ms[i];
        if (a->state != MS_FLY || !a->is_abm) continue;
        int t = a->target;
        if (t < 0 || t >= g_ms_n) { a->state = MS_DOWN; continue; }
        ms_t *tgt = &g_ms[t];
        if (tgt->state != MS_FLY) { a->state = MS_DOWN; continue; }

        int ax_ = a->abm_sx + (a->abm_tx - a->abm_sx) * a->abm_prog / 1024;
        int ay_ = a->abm_sy + (a->abm_ty - a->abm_sy) * a->abm_prog / 1024;
        int tx_, ty_;
        missile_pos(tgt, tgt->prog, &tx_, &ty_);

        int dx = ax_ - tx_, dy = ay_ - ty_;
        if (dx * dx + dy * dy <= DSCR_INTERCEPT_RADIUS * DSCR_INTERCEPT_RADIUS ||
            a->abm_prog >= 1024) {
            boom_start(BOOM_INTERCEPT, tx_, ty_);
            tgt->state = MS_DOWN;
            a->state = MS_DOWN;
            g_targets_in_air--;
            g_intercepted++;
            msg_spawn("Перехват выполнен", (int)(g_cell_h + 6), COL_TEXT);
        }
    }

    //---- 5. Взрывы: старение ----
    for (int i = 0; i < DSCR_MAX_BOOMS; i++) {
        boom_t *b = &g_boom[i];
        if (!b->active) continue;
        b->age += dt;
        b->r = 1 + (b->r_max - 1) * b->age / b->life;
        if (b->age >= b->life) b->active = 0;
    }

    //---- 6. Надписи: истечение ----
    for (int i = 0; i < DSCR_MAX_MSGS; i++) {
        msg_t *m = &g_msg[i];
        if (m->active && (int)g_now >= m->die) msg_erase(m);
    }

    //---- 7. Выжигание следов + отрисовка текущего кадра ----
    for (int i = 0; i < g_ms_n; i++) {
        ms_t *m = &g_ms[i];
        if (m->state != MS_FLY) continue;
        if (m->is_abm) {
            int ax_ = m->abm_sx + (m->abm_tx - m->abm_sx) * m->abm_prog / 1024;
            int ay_ = m->abm_sy + (m->abm_ty - m->abm_sy) * m->abm_prog / 1024;
            if (m->abm_bx < 0) { m->abm_bx = ax_; m->abm_by = ay_; }
            else {
                int ddx = ax_ - m->abm_bx, ddy = ay_ - m->abm_by;
                if (ddx * ddx + ddy * ddy >= 64) {
                    burn_px(ax_, ay_, COL_ABM);
                    m->abm_bx = ax_; m->abm_by = ay_;
                }
            }
            gr_fill(ax_ - 1, ay_ - 1, 3, 3, COL_ABM);
            m->cx = ax_; m->cy = ay_;
        } else {
            int mx_, my_;
            missile_pos(m, m->prog, &mx_, &my_);
            uint32_t col = traj_color(m);
            //пунктирный след (как на трекинговых дисплеях)
            int seg = m->prog / SEG_SUB;
            if (seg / 2 > m->trail_i) {
                m->trail_i = seg / 2;
                burn_px(mx_, my_, col);
            }
            if (m->wave == WV_PERIM) {
                gr_fill(mx_ - 2, my_ - 2, 5, 5, col);   // маркер крупнее
                if ((g_now / 10) & 1)                   // боевой сигнал мигает
                    gr_fill(mx_ - 1, my_ - 1, 3, 3, COL_FLASH);
            } else {
                gr_fill(mx_ - 1, my_ - 1, 3, 3, col);
            }
            m->cx = mx_; m->cy = my_;
        }
    }
    for (int i = 0; i < DSCR_MAX_BOOMS; i++) {
        boom_t *b = &g_boom[i];
        if (b->active) boom_draw(b);
    }

    //---- 8. Случайные тревожные надписи ----
    if (g_targets_in_air > 0 && (int)(rnd() % 100) < dt * 2) msg_random_flight();

    //---- 9. Табло (только при изменении) ----
    {
        static int last_air = -1, last_int = -1, last_str = -1;
        if (g_targets_in_air != last_air || g_intercepted != last_int ||
            g_struck != last_str) {
            last_air = g_targets_in_air;
            last_int = g_intercepted;
            last_str = g_struck;
            led_draw();
        }
    }
}

// ============================================================
// Финал цикла: итоговые надписи + обратный отсчет
// ============================================================
//Y-строка отсчета (общая для отрисовки и стирания)
static int countdown_y(void)
{
    int y = g_my + g_mh + 6;
    if (y + (int)g_cell_h > g_sh) y = g_sh - (int)g_cell_h - 1;
    return y;
}

static void draw_countdown(int secs)
{
    char buf[48];
    static const char *pre = "Новый цикл через ";
    static const char *post = " сек";
    int k = 0;
    const char *s = pre;
    while (*s) buf[k++] = *s++;
    buf[k++] = (char)('0' + (secs / 10) % 10);
    buf[k++] = (char)('0' + secs % 10);
    s = post;
    while (*s) buf[k++] = *s++;
    buf[k] = 0;
    int y = countdown_y();
    gr_fill(4, y - 2, (int)g_cell_w * 30 + 8, (int)g_cell_h + 4, COL_BG);
    draw_text(4, y, buf, COL_LED);
}

//Стереть строку обратного отсчета (перед новым циклом)
static void countdown_erase(void)
{
    int y = countdown_y();
    gr_fill(4, y - 2, (int)g_cell_w * 30 + 8, (int)g_cell_h + 4, COL_BG);
}

static void aftermath_begin(void)
{
    g_wave_running = 0;
    g_aftermath_start = (int)g_now;

    //центральные надписи поверх карты (сотрутся первым blit'ом нового цикла)
    int cy = g_my + g_mh / 2 - (int)g_cell_h * 2;
    const char *l1 = "УНИЧТОЖЕНО";
    const char *l2 = "Противник выведен из строя";
    const char *l3 = "Потери приняты. Готовность к ответному удару";
    int w1 = utf8_cps(l1) * (int)g_cell_w;
    int w2 = utf8_cps(l2) * (int)g_cell_w;
    int w3 = utf8_cps(l3) * (int)g_cell_w;
    draw_text(g_mx + g_mw / 2 - w1 / 2, cy, l1, COL_LED);
    draw_text(g_mx + g_mw / 2 - w1 / 2 + 1, cy, l1, COL_LED);   // псевдожирный
    draw_text(g_mx + g_mw / 2 - w2 / 2, cy + (int)g_cell_h + 4, l2, COL_TEXT);
    draw_text(g_mx + g_mw / 2 - w3 / 2, cy + (int)g_cell_h * 2 + 8, l3, COL_TEXT);
    //нижняя полоса чистится под итоговые надписи и отсчет:
    //надписи цикла могли занять левую часть, куда ляжет строка отсчета
    for (int i = 0; i < DSCR_MAX_MSGS; i++) {
        msg_t *m = &g_msg[i];
        if (m->active && m->y >= g_my + g_mh) msg_erase(m);
    }
    msg_spawn("Уничтожено", g_my + g_mh + 6, COL_ALERT);
}

// ============================================================
// Жизненный цикл
// ============================================================
static void dscr_exit(void)
{
    //вернуть консоль в исходное состояние
    u_tty_set_flags(TTY_ECHO, TTY_ECHO | TTY_KBD_RAW);
    clear_screen();
}

int main(int argc, char *argv[])
{
    (void)argc; (void)argv;

    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);
    u_get_console_geometry(&g_cols, &g_rows, &g_cell_w, &g_cell_h);
    g_sw = (int)(g_cols * g_cell_w);
    g_sh = (int)(g_rows * g_cell_h);

    if (g_sw < 320 || g_sh < 200) {
        u_tty_set_flags(TTY_ECHO, TTY_ECHO | TTY_KBD_RAW);
        clear_screen();
        draw_text(0, 0, "dscr: console too small (need >= 320x200)", COL_ALERT);
        return 0;
    }

    //формат пикселей активного видеорежима: blit-буферы обязаны ему соответствовать
    if (u_gr_current_mode(&g_mode) != 0 || g_mode.bpp == 0) {
        u_tty_set_flags(TTY_ECHO, TTY_ECHO | TTY_KBD_RAW);
        clear_screen();
        draw_text(0, 0, "dscr: no active graphics driver", COL_ALERT);
        return 0;
    }
    g_bpp_bytes = (int)((g_mode.bpp + 7) / 8);   //15 -> 2 байта
    g_blit_ok = (g_mode.bpp >= 16);

    //карта: центральные 72% высоты, верх/низ — полосы для надписей и табло
    g_mx = 0;
    g_my = g_sh * 14 / 100;
    g_mw = g_sw;
    g_mh = g_sh * 72 / 100;
    g_bg_w = g_mw;
    g_bg_h = g_mh;

    //буфер фона (страницами кучи, подряд — bump-аллокатор ядра отдает
    //последовательные VA; проверяем непрерывность, чтобы не рисовать вслепую)
    int need = (int)(((uint32_t)g_mw * (uint32_t)g_mh * (uint32_t)g_bpp_bytes + 4095) / 4096);
    char *first = (char *)u_alloc_page();
    if (!first || need <= 1) {
        dscr_exit();
        return 0;
    }
    for (int i = 1; i < need; i++) {
        char *pg = (char *)u_alloc_page();
        if (!pg || pg != first + (long)i * 4096) {   // разрыв — откат
            dscr_exit();
            return 0;
        }
    }
    g_bg = (uint8_t *)first;

    //буфер для blit-вставок (тоже подряд, той же схемой)
    int need_t = (int)((BLIT_TMP_W * BLIT_TMP_H * (uint32_t)g_bpp_bytes + 4095) / 4096);
    char *first_t = (char *)u_alloc_page();
    if (!first_t) {
        dscr_exit();
        return 0;
    }
    for (int i = 1; i < need_t; i++) {
        char *pg = (char *)u_alloc_page();
        if (!pg || pg != first_t + i * 4096) {
            dscr_exit();
            return 0;
        }
    }
    g_blit_tmp = (uint8_t *)first_t;

    g_rng = get_ticks() | 1;
    g_now = get_ticks();

    //поле консоли: залить, карту — одним blit'ом
    gr_fill(0, 0, g_sw, g_sh, COL_BG);
    spawn_wave();
    msg_spawn("Система предупреждения о ракетном нападении", g_my + g_mh + 6, COL_TEXT);

    int last_secs = -1;

    while (1) {
        if (u_kbhit()) { u_read_scancode(); break; }

        uint32_t t2 = get_ticks();
        int dt = (int)(t2 - g_now);
        g_now = t2;
        //yield при единственной задаче возвращается МГНОВЕННО (schedule видит
        //только себя и возвращается в нее же), поэтому между тиками (100 Гц)
        //цикл крутится много раз с dt=0. Клампить 0 в 1 нельзя — ракеты
        //ускоряются в сотни раз. Не прошел реальный тик — только ждем.
        if (dt <= 0) { yield(); continue; }
        if (dt > 30) dt = 30;

        frame(dt);

        if (g_wave_running) {
            //все ли долетело/перехвачено?
            int busy = 0;
            for (int i = 0; i < g_ms_n; i++)
                if (g_ms[i].state == MS_WAIT || g_ms[i].state == MS_FLY) busy = 1;
            for (int i = 0; i < DSCR_MAX_BOOMS; i++)
                if (g_boom[i].active) busy = 1;
            if (!busy) aftermath_begin();
        } else {
            int elapsed = (int)g_now - g_aftermath_start;
            int left = DSCR_WAVE_PAUSE_SEC - elapsed / 100;
            if (left < 0) left = 0;
            if (left != last_secs) {
                last_secs = left;
                draw_countdown(left);
            }
            //небольшая пауза после показа «00», чтобы отсчет был виден
            if (elapsed >= DSCR_WAVE_PAUSE_SEC * 100 + 50) {
                last_secs = -1;
                countdown_erase();               // убрать строку отсчета
                spawn_wave();
            }
        }

        yield();
    }

    dscr_exit();
    return 0;
}
