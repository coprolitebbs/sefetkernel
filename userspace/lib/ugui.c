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

//ugui.c - библиотека отрисовки оконного интерфейса SefetOS (подобие gtk).
//См. ugui.h: раскладка атласов, модель канваса, список виджетов.
#include <stddef.h>
#include "../include/ugui.h"
#include "../include/uimage.h"
#include "../include/umemory.h"
#include "../include/ustd.h"
#include "../../include-kernel/font.h"
#include "../../include-kernel/font_data.h"   //font_data[256][8], общий с ядром массив глифов
#include "../../include-kernel/font_upper.h"
#include "../../include-kernel/lib.h"

//================= Канвас =================

int ugui_canvas_init(ugui_canvas_t *c, uint32_t w, uint32_t h, uint32_t cpp)
{
    if (!c || w == 0 || h == 0 || (cpp != 4 && cpp != 3 && cpp != 2)) return -1;
    c->w = w;
    c->h = h;
    c->cpp = cpp;
    c->pix = (uint8_t *)malloc((size_t)w * h * cpp);
    if (!c->pix)
    {
        c->w = c->h = 0;
        return -1;
    }
    memset(c->pix, 0, (size_t)w * h * cpp);
    c->owns_pix = 1;
    ugui_reset_clip(c);   //клип по умолчанию - весь канвас
    return 0;
}

int ugui_canvas_attach(ugui_canvas_t *c, uint32_t w, uint32_t h,
                       uint32_t cpp, uint8_t *pix)
{
    if (!c || !pix || w == 0 || h == 0 || (cpp != 4 && cpp != 3 && cpp != 2))
    {
        return -1;
    }
    c->w = w;
    c->h = h;
    c->cpp = cpp;
    c->pix = pix;
    c->owns_pix = 0;   //общая память GUI-слота - освобождает ядро (WIN_CLOSE)
    ugui_reset_clip(c);   //клип по умолчанию - весь канвас
    return 0;
}

void ugui_canvas_free(ugui_canvas_t *c)
{
    if (!c) return;
    if (c->owns_pix) free(c->pix);
    c->pix = 0;
    c->w = c->h = 0;
}

//Клип канваса (глобальные переменные - библиотека однопоточная)
static int32_t g_clip_x0, g_clip_y0, g_clip_x1, g_clip_y1;   //x1/y1 не включены

void ugui_set_clip(ugui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!c) return;
    g_clip_x0 = x; g_clip_y0 = y;
    g_clip_x1 = x + w; g_clip_y1 = y + h;
    if (g_clip_x0 < 0) g_clip_x0 = 0;
    if (g_clip_y0 < 0) g_clip_y0 = 0;
    if (g_clip_x1 > (int32_t)c->w) g_clip_x1 = (int32_t)c->w;
    if (g_clip_y1 > (int32_t)c->h) g_clip_y1 = (int32_t)c->h;
}

void ugui_reset_clip(ugui_canvas_t *c)
{
    if (!c) return;
    g_clip_x0 = 0; g_clip_y0 = 0;
    g_clip_x1 = (int32_t)c->w; g_clip_y1 = (int32_t)c->h;
}

//================= Пиксельные примитивы =================

//Цвет 0x00RRGGBB -> байты B,G,R (A всегда 255)
static inline void color_split(uint32_t color, uint8_t *b, uint8_t *g, uint8_t *r)
{
    *r = (uint8_t)((color >> 16) & 0xFF);
    *g = (uint8_t)((color >> 8) & 0xFF);
    *b = (uint8_t)(color & 0xFF);
}

//Записать пиксель B,G,R в канвас в его формате:
//cpp==4 - B,G,R,A; cpp==3 - B,G,R; cpp==2 - uint16 LE RGB565
static inline void px_store(const ugui_canvas_t *c, uint8_t *p,
                            uint8_t b, uint8_t g, uint8_t r)
{
    if (c->cpp == 2)
    {
        *(uint16_t *)p = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        return;
    }
    p[0] = b; p[1] = g; p[2] = r;
    if (c->cpp == 4) p[3] = 255;
}

//Прочитать пиксель канваса как B,G,R (для 16bpp - распаковка 565 c дублированием
//старших бит в младшие, чтобы 0x1F давал 0xFF)
static inline void px_load(const ugui_canvas_t *c, const uint8_t *p,
                           uint8_t *b, uint8_t *g, uint8_t *r)
{
    if (c->cpp == 2)
    {
        uint16_t v = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
        *r = (uint8_t)((((v >> 11) & 0x1F) << 3) | ((v >> 13) & 0x07));
        *g = (uint8_t)((((v >> 5)  & 0x3F) << 2) | ((v >>  9) & 0x03));
        *b = (uint8_t)(((v        & 0x1F) << 3) | ((v >>  2) & 0x07));
        return;
    }
    *b = p[0]; *g = p[1]; *r = p[2];
}

static inline void px_set(ugui_canvas_t *c, int32_t x, int32_t y,
                          uint8_t b, uint8_t g, uint8_t r)
{
    if (x < g_clip_x0 || x >= g_clip_x1 || y < g_clip_y0 || y >= g_clip_y1) return;
    uint8_t *p = c->pix + ((size_t)y * c->w + x) * c->cpp;
    px_store(c, p, b, g, r);
}

void ugui_fill_rect(ugui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    if (!c || !c->pix || w <= 0 || h <= 0) return;
    if (x < g_clip_x0) { w -= g_clip_x0 - x; x = g_clip_x0; }
    if (y < g_clip_y0) { h -= g_clip_y0 - y; y = g_clip_y0; }
    if (x + w > g_clip_x1) w = g_clip_x1 - x;
    if (y + h > g_clip_y1) h = g_clip_y1 - y;
    if (w <= 0 || h <= 0) return;

    uint8_t b, g, r;
    color_split(color, &b, &g, &r);
    uint32_t cpp = c->cpp;
    //Первый ряд красим по пикселям, остальные - копией первого ряда:
    //заливка однотонная, px_store на каждый пиксель каждой строки -
    //основной расход декора/сетки терминала. memcpy строк дешевле
    uint8_t *first = c->pix + ((size_t)y * c->w + x) * cpp;
    uint8_t *row = first;
    for (int32_t xx = 0; xx < w; xx++)
    {
        px_store(c, row, b, g, r);
        row += cpp;
    }
    size_t rowbytes = (size_t)w * cpp;
    size_t stride = (size_t)c->w * cpp;
    for (int32_t yy = 1; yy < h; yy++)
    {
        memcpy(first + (size_t)yy * stride, first, rowbytes);
    }
}

void ugui_fill_gradient_v(ugui_canvas_t *c, uint32_t color_top, uint32_t color_bottom)
{
    if (!c || !c->pix || c->h == 0) return;
    uint8_t tb, tg, tr, bb, bg, br;
    color_split(color_top, &tb, &tg, &tr);
    color_split(color_bottom, &bb, &bg, &br);
    uint32_t cpp = c->cpp;

    uint32_t last = c->h - 1;
    for (uint32_t y = 0; y < c->h; y++)
    {
        //Линейная интерполяция по строке,
        //На последней строке точно color_bottom
        uint32_t k = (last > 0) ? y : 0;
        int32_t db = (int32_t)bb - (int32_t)tb;
        int32_t dg = (int32_t)bg - (int32_t)tg;
        int32_t dr = (int32_t)br - (int32_t)tr;
        uint8_t b = (uint8_t)((int32_t)tb + (db * (int32_t)k) / (int32_t)last);
        uint8_t g = (uint8_t)((int32_t)tg + (dg * (int32_t)k) / (int32_t)last);
        uint8_t r = (uint8_t)((int32_t)tr + (dr * (int32_t)k) / (int32_t)last);

        uint8_t *row = c->pix + ((size_t)y * c->w) * cpp;
        for (uint32_t x = 0; x < c->w; x++)
        {
            px_store(c, row, b, g, r);
            row += cpp;
        }
    }
}

void ugui_blit_region(ugui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!c || !c->pix || w <= 0 || h <= 0) return;
    if (x < 0 || y < 0 || x + w > (int32_t)c->w || y + h > (int32_t)c->h) return;

    uint32_t row_bytes = (uint32_t)w * c->cpp;
    if (x == 0 && (uint32_t)w == c->w)
    {
        //Полноширинный регион: Строки канваса и так непрерывны
        u_fb_blit(0, y, w, h, c->pix + (size_t)y * c->w * c->cpp);
        return;
    }

    //Общий случай - Соберём компактный буфер w*(bpp/8) на строку.
    //Буфер кэшируется (растет по мере надобности, живет до конца процесса):
    //malloc/free на каждый блит_LARGE-путь аллокатора - страница ядра
    //на запрос и на free - на медленной машине это заметные
    //2h сисколлов на каждый регион перерисовки
    static uint8_t *g_blit_stage = NULL;
    static uint32_t g_blit_stage_cap = 0;
    uint32_t bytes = row_bytes * (uint32_t)h;
    if (!g_blit_stage || g_blit_stage_cap < bytes)
    {
        uint8_t *nb = (uint8_t *)malloc(bytes);
        if (!nb) return;
        free(g_blit_stage);
        g_blit_stage = nb;
        g_blit_stage_cap = bytes;
    }
    for (int32_t yy = 0; yy < h; yy++)
    {
        memcpy(g_blit_stage + (size_t)yy * row_bytes,
               c->pix + ((size_t)(y + yy) * c->w + x) * c->cpp,
               row_bytes);
    }
    u_fb_blit(x, y, w, h, g_blit_stage);
}

//================= Атласы =================

//Коллбеки прогресса uimage:
//Атласы маленькие, печатать нечего, тихие заглушки
static void ugui_ld_start(uint32_t min_val, uint32_t max_val)
{
    (void)min_val;
    (void)max_val;
}

static void ugui_ld_step(uint32_t current_point)
{
    (void)current_point;
}

static void ugui_ld_stop(void)
{
}

int ugui_atlas_load(const char *path, ugui_atlas_img_t *out)
{
    if (!path || !out) return -1;
    uint32_t w = 0, h = 0;
    if (uimage_probe_size(path, &w, &h) != 0) return -1;

    static img_loading_struct_t loading;
    loading.start_loading_phase = ugui_ld_start;
    loading.loading_page_step   = ugui_ld_step;
    loading.stop_loading_phase  = ugui_ld_stop;

    //Нативный размер: 1:1, 32bpp B,G,R,A, pitch = w*4
    uint8_t *img = load_image_to_buffer(path, w, h, 32, w * 4, 0, &loading);
    if (!img) return -1;

    out->img = img;
    out->w = w;
    out->h = h;
    return 0;
}

int ugui_cursors_load(const char *path, ugui_atlas_img_t *out)
{
    return ugui_atlas_load(path, out);
}

void ugui_atlas_free(ugui_atlas_img_t *a)
{
    if (!a) return;
    free(a->img);
    a->img = 0;
    a->w = a->h = 0;
}

//Альфа-смешение одного пикселя атласа с пикселем канваса (src-over)
static inline void px_blend_atlas(ugui_canvas_t *c, int32_t x, int32_t y,
                                  const uint8_t *src)
{
    if (x < g_clip_x0 || x >= g_clip_x1 || y < g_clip_y0 || y >= g_clip_y1) return;
    uint8_t *dst = c->pix + ((size_t)y * c->w + x) * c->cpp;
    uint8_t a = src[3];
    if (a == 0) return;
    if (a == 255)
    {
        px_store(c, dst, src[0], src[1], src[2]);
        return;
    }
    //Фон канваса под пикселем (для 16bpp - распаковка 565)
    uint8_t db, dg, dr;
    px_load(c, dst, &db, &dg, &dr);
    uint32_t ia = 255u - a;
    db = (uint8_t)((src[0] * a + db * ia) / 255u);
    dg = (uint8_t)((src[1] * a + dg * ia) / 255u);
    dr = (uint8_t)((src[2] * a + dr * ia) / 255u);
    px_store(c, dst, db, dg, dr);
}

void ugui_tile(ugui_canvas_t *c, const ugui_atlas_img_t *a,
               int32_t sx, int32_t sy, int32_t sw, int32_t sh,
               int32_t dx, int32_t dy)
{
    if (!c || !c->pix || !a || !a->img) return;
    if (sw <= 0 || sh <= 0) return;
    //Цикл сразу ограничен клипом:
    //Частичная перерисовка большого окна (полоса/прямоугольник повреждения)
    int32_t yy0 = 0, yy1 = sh, xx0 = 0, xx1 = sw;
    if (dy < g_clip_y0)          yy0 = g_clip_y0 - dy;
    if (dy + sh > g_clip_y1)     yy1 = g_clip_y1 - dy;
    if (dx < g_clip_x0)          xx0 = g_clip_x0 - dx;
    if (dx + sw > g_clip_x1)     xx1 = g_clip_x1 - dx;
    if (yy0 < 0) yy0 = 0;
    if (xx0 < 0) xx0 = 0;
    if (yy1 > sh) yy1 = sh;
    if (xx1 > sw) xx1 = sw;
    for (int32_t yy = yy0; yy < yy1; yy++)
    {
        int32_t syy = sy + yy;
        if (syy < 0 || syy >= (int32_t)a->h) continue;
        const uint8_t *srow = a->img + ((size_t)syy * a->w + sx) * 4;
        for (int32_t xx = xx0; xx < xx1; xx++)
        {
            int32_t sxx = sx + xx;
            if (sxx < 0 || sxx >= (int32_t)a->w) continue;
            px_blend_atlas(c, dx + xx, dy + yy, srow + (size_t)xx * 4);
        }
    }
}

void ugui_tile_fill(ugui_canvas_t *c, const ugui_atlas_img_t *a,
                    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                    int32_t dx, int32_t dy, int32_t dw, int32_t dh)
{
    if (!c || !a || !a->img || sw <= 0 || sh <= 0) return;
    //Цикл сразу ограничен клипом (см. ugui_tile)
    int32_t yy0 = 0, yy1 = dh, xx0 = 0, xx1 = dw;
    if (dy < g_clip_y0)          yy0 = g_clip_y0 - dy;
    if (dy + dh > g_clip_y1)     yy1 = g_clip_y1 - dy;
    if (dx < g_clip_x0)          xx0 = g_clip_x0 - dx;
    if (dx + dw > g_clip_x1)     xx1 = g_clip_x1 - dx;
    if (yy0 < 0) yy0 = 0;
    if (xx0 < 0) xx0 = 0;
    if (yy1 > dh) yy1 = dh;
    if (xx1 > dw) xx1 = dw;
    for (int32_t yy = yy0; yy < yy1; yy++)
    {
        int32_t syy = sy + (yy % sh);
        //Строка источника: База + syy*w (x-смещение добавляет sxx, без двойного учета sx).
        //Фаза узора считается от начала прямоугольника назначения (yy/xx)
        const uint8_t *srow = a->img + ((size_t)syy * a->w + sx) * 4;
        for (int32_t xx = xx0; xx < xx1; xx++)
        {
            int32_t sxx = xx % sw;
            px_blend_atlas(c, dx + xx, dy + yy, srow + (size_t)sxx * 4);
        }
    }
}

void ugui_nine(ugui_canvas_t *c, const ugui_atlas_img_t *a,
               int32_t sx, int32_t sy, int32_t sw, int32_t sh, uint32_t border,
               int32_t dx, int32_t dy, int32_t dw, int32_t dh)
{
    if (!c || !a || !a->img || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if ((int32_t)border * 2 > sw || (int32_t)border * 2 > sh) border = 0;
    uint32_t B = border;

    //Углы
    ugui_tile(c, a, sx, sy, B, B, dx, dy);                                       //NW
    ugui_tile(c, a, sx + sw - B, sy, B, B, dx + dw - B, dy);                     //NE
    ugui_tile(c, a, sx, sy + sh - B, B, B, dx, dy + dh - B);                     //SW
    ugui_tile(c, a, sx + sw - B, sy + sh - B, B, B, dx + dw - B, dy + dh - B);   //SE

    //Края (тайлинг)
    int32_t midw = dw - 2 * (int32_t)B;
    int32_t midh = dh - 2 * (int32_t)B;
    if (midw > 0)
    {
        ugui_tile_fill(c, a, sx + B, sy, sw - 2 * B, B, dx + B, dy, midw, B);                 //N
        ugui_tile_fill(c, a, sx + B, sy + sh - B, sw - 2 * B, B, dx + B, dy + dh - B, midw, B); //S
    }
    if (midh > 0)
    {
        ugui_tile_fill(c, a, sx, sy + B, B, sh - 2 * B, dx, dy + B, B, midh);                 //W
        ugui_tile_fill(c, a, sx + sw - B, sy + B, B, sh - 2 * B, dx + dw - B, dy + B, B, midh); //E
    }
    if (midw > 0 && midh > 0)
    {
        ugui_tile_fill(c, a, sx + B, sy + B, sw - 2 * B, sh - 2 * B,
                       dx + B, dy + B, midw, midh);  //центр
    }
}

//================= Текст =================

//Шрифт vga-8x8, собранный из общего с ядром font_data.c
static font_glyph_t g_ugui_glyphs[256];
static font_t g_ugui_font;
static int g_font_ready = 0;

static void ugui_font_build(void);

static void ugui_font_init_once(void)
{
    if (g_font_ready) return;
    g_font_ready = 1;
    ugui_font_build();
}

static void ugui_font_build(void)
{
    uint32_t n = 0;
    for (uint32_t b = 0; b < 256; b++)
    {
        uint32_t cp = (b < 0x80) ? b : cp866_upper[b - 0x80];
        g_ugui_glyphs[n].codepoint = cp;
        g_ugui_glyphs[n].width     = 8;
        g_ugui_glyphs[n].height    = 8;
        g_ugui_glyphs[n].rows      = &font_data[b][0];
        n++;
    }
    //Пустые байты 0 оставляем: cp=0 никогда не ищется (UTF-8 не дает 0)
    g_ugui_font.name          = "vga-8x8";
    g_ugui_font.cell_width    = 8;
    g_ugui_font.cell_height   = 8;
    g_ugui_font.bytes_per_row = 1;
    g_ugui_font.glyphs        = g_ugui_glyphs;
    g_ugui_font.glyph_count   = n;
    //Fallback - квадратик U+25A0 (0xDF в CP866)
    for (uint32_t i = 0; i < n; i++)
    {
        if (g_ugui_glyphs[i].codepoint == 0x25A0)
        {
            g_ugui_font.fallback = &g_ugui_glyphs[i];
            break;
        }
    }
}

//Линейный поиск (как в font.c): cp -> глиф; NULL = нет и fallback нет
static const font_glyph_t *ugui_glyph_lookup(uint32_t cp)
{
    for (uint32_t i = 0; i < g_ugui_font.glyph_count; i++)
    {
        if (g_ugui_glyphs[i].codepoint == cp) return &g_ugui_glyphs[i];
    }
    return g_ugui_font.fallback;
}

//Декодер UTF-8: Возвращает codepoint, p продвигается (bad seq -> 0xFFFD, +1 байт)
static uint32_t ugui_utf8_next(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    uint8_t c = *s;
    if (c == 0) return 0;
    (*p)++;
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0)
    {
        uint8_t c1 = s[1];
        if ((c1 & 0xC0) == 0x80)
        {
            (*p)++;
            return ((uint32_t)(c & 0x1F) << 6) | (c1 & 0x3F);
        }
        return 0xFFFD;
    }
    if ((c & 0xF0) == 0xE0)
    {
        uint8_t c1 = s[1], c2 = s[2];
        if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80)
        {
            (*p) += 2;
            return ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(c1 & 0x3F) << 6) | (c2 & 0x3F);
        }
        return 0xFFFD;
    }
    if ((c & 0xF8) == 0xF0)
    {
        uint8_t c1 = s[1], c2 = s[2], c3 = s[3];
        if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80)
        {
            (*p) += 3;
            return ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(c1 & 0x3F) << 12) |
                   ((uint32_t)(c2 & 0x3F) << 6) | (c3 & 0x3F);
        }
        return 0xFFFD;
    }
    return 0xFFFD;
}

uint32_t ugui_utf8_len(const char *utf8)
{
    ugui_font_init_once();
    uint32_t n = 0;
    const char *p = utf8;
    while (*p)
    {
        uint32_t cp = ugui_utf8_next(&p);
        if (cp == 0) break;
        n++;
    }
    return n;
}

//Рисование одного глифа 1bpp в канвас с клипом, возвращает ширину глифа.
//Биты строки глифа красятся горизонтальными пробегами (spans)
static int32_t ugui_glyph_draw(ugui_canvas_t *c, const font_glyph_t *g,
                               int32_t x, int32_t y, uint8_t b, uint8_t gr, uint8_t rr)
{
    if (!g || !g->rows) return 8;
    uint32_t cpp = c->cpp;
    for (uint32_t ry = 0; ry < g->height; ry++)
    {
        int32_t py = y + (int32_t)ry;
        if (py < g_clip_y0 || py >= g_clip_y1) continue;   //строка вне клипа целиком
        uint8_t bits = g->rows[ry];
        uint32_t rx = 0;
        while (rx < g->width)
        {
            if (!(bits & (0x80u >> rx))) { rx++; continue; }
            uint32_t rs = rx;   //начало пробега установленных бит
            while (rx < g->width && (bits & (0x80u >> rx))) rx++;
            int32_t sx = x + (int32_t)rs;
            int32_t ex = x + (int32_t)rx;
            if (sx < g_clip_x0) sx = g_clip_x0;
            if (ex > g_clip_x1) ex = g_clip_x1;
            if (sx < ex)
            {
                uint8_t *p = c->pix + ((size_t)py * c->w + sx) * cpp;
                for (int32_t xx = sx; xx < ex; xx++)
                {
                    px_store(c, p, b, gr, rr);
                    p += cpp;
                }
            }
        }
    }
    return g->width;
}

int32_t ugui_text(ugui_canvas_t *c, int32_t x, int32_t y, const char *utf8, uint32_t color)
{
    if (!c || !utf8) return 0;
    ugui_font_init_once();
    uint8_t b, g, r;
    color_split(color, &b, &g, &r);
    int32_t cx = x;
    const char *p = utf8;
    while (*p)
    {
        uint32_t cp = ugui_utf8_next(&p);
        if (cp == 0) break;
        const font_glyph_t *gl = ugui_glyph_lookup(cp);
        cx += ugui_glyph_draw(c, gl, cx, y, b, g, r);
    }
    return cx - x;
}

int32_t ugui_text_width(const char *utf8)
{
    return (int32_t)ugui_utf8_len(utf8) * 8;
}

//--- Редактирование UTF-8 буфера по глифной каретке ---

//Байтовая позиция глифа index в буфере (буфер всегда валидный UTF-8)
static uint32_t ugui_utf8_byte_at(const char *buf, uint32_t glyph_index)
{
    uint32_t pos = 0;
    uint32_t n = 0;
    while (buf[pos] != '\0' && n < glyph_index)
    {
        uint8_t c = (uint8_t)buf[pos];
        uint32_t adv = 1;
        if ((c & 0xE0) == 0xC0) adv = 2;
        else if ((c & 0xF0) == 0xE0) adv = 3;
        else if ((c & 0xF8) == 0xF0) adv = 4;
        pos += adv;
        n++;
    }
    return pos;
}

int ugui_edit_insert(char *buf, uint32_t max_bytes, uint32_t *caret_glyph, uint32_t cp)
{
    if (!buf || !caret_glyph || cp == 0) return -1;
    ugui_font_init_once();
    uint32_t len = (uint32_t)strlen(buf);

    //Кодировка codepoint в UTF-8 (1..4 байта)
    char tmp[4];
    uint32_t tn = 0;
    if (cp < 0x80)              { tmp[tn++] = (char)cp; }
    else if (cp < 0x800)        { tmp[tn++] = (char)(0xC0 | (cp >> 6));
                                  tmp[tn++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000)      { tmp[tn++] = (char)(0xE0 | (cp >> 12));
                                  tmp[tn++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                                  tmp[tn++] = (char)(0x80 | (cp & 0x3F)); }
    else                        { tmp[tn++] = (char)(0xF0 | (cp >> 18));
                                  tmp[tn++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                                  tmp[tn++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                                  tmp[tn++] = (char)(0x80 | (cp & 0x3F)); }

    uint32_t at = ugui_utf8_byte_at(buf, *caret_glyph);
    if (len + tn + 1 > max_bytes) return -1;

    //Сдвиг хвоста вправо (включая терминатор)
    for (uint32_t i = len + 1; i > at; i--) buf[i + tn - 1] = buf[i - 1];
    for (uint32_t i = 0; i < tn; i++) buf[at + i] = tmp[i];
    (*caret_glyph)++;
    return 0;
}

int ugui_edit_backspace(char *buf, uint32_t *caret_glyph)
{
    if (!buf || !caret_glyph) return -1;
    ugui_font_init_once();
    if (*caret_glyph == 0) return -1;
    uint32_t end = ugui_utf8_byte_at(buf, *caret_glyph);        //позиция каретки
    uint32_t start = ugui_utf8_byte_at(buf, *caret_glyph - 1);  //начало удаляемого глифа
    for (uint32_t i = start; i <= (uint32_t)strlen(buf); i++)
    {
        buf[i] = buf[i + (end - start)];
    }
    (*caret_glyph)--;
    return 0;
}

//================= Виджеты =================


void ugui_window(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                 int32_t x, int32_t y, int32_t w, int32_t h,
                 const char *title, uint32_t flags, int focused,
                 ugui_rect_t *btns)
{
    if (!c || !atlas || w < 24 || h < UGUI_TITLE_H + 4) return;
    if (btns) memset(btns, 0, sizeof(ugui_rect_t) * 3);

    //Рамка окна 1px
    ugui_fill_rect(c, x, y, w, 1, UGUI_C_OUTLINE);
    ugui_fill_rect(c, x, y + h - 1, w, 1, UGUI_C_OUTLINE);
    ugui_fill_rect(c, x, y, 1, h, UGUI_C_OUTLINE);
    ugui_fill_rect(c, x + w - 1, y, 1, h, UGUI_C_OUTLINE);

    //Заголовок окна: Внутренняя полоса тайла заголовка (строки 1..18, столбцы 1..22) тайлится
    //по горизонтали, синяя полоса с тёмной нижней кромкой (J) получается сама
    ugui_tile_fill(c, atlas, 1, 1, 22, UGUI_TITLE_H, x + 1, y + 1, w - 2, UGUI_TITLE_H);

    //Заголовок: Белым с тенью
    if (title)
    {
        int32_t tw = ugui_text_width(title);
        int32_t tx = x + (w - tw) / 2;
        int32_t ty = y + 1 + (UGUI_TITLE_H - 8) / 2;
        if (focused)
        {
            ugui_text(c, tx + 1, ty + 1, title, UGUI_C_TITLE_SHAD);
            ugui_text(c, tx, ty, title, UGUI_C_TITLE);
        }
        else
        {
            ugui_text(c, tx, ty, title, UGUI_C_TITLE_DIM);
        }
    }

    //Кнопки окна справа (close/min/max), 1px между кнопками, отступ 2px от рамки
    int32_t bx = x + w - 2 - UGUI_WBTN_SIZE;
    int32_t by = y + 2;
    int idx = 0;
    static const int btn_tile_x[3] = { 0, 14, 28 };   //close, min, max в атласе
    uint32_t fl[3] = { UGUI_BTN_CLOSE, UGUI_BTN_MIN, UGUI_BTN_MAX };
    for (int k = 0; k < 3; k++)
    {
        if (flags & fl[k])
        {
            //state передаётся отдельно - тут рисуем normal-состояние
            ugui_tile(c, atlas, btn_tile_x[k], 38, UGUI_WBTN_SIZE, UGUI_WBTN_SIZE, bx, by);
            if (btns)
            {
                btns[idx].x = bx; btns[idx].y = by;
                btns[idx].w = UGUI_WBTN_SIZE; btns[idx].h = UGUI_WBTN_SIZE;
            }
            idx++;
            bx -= UGUI_WBTN_SIZE + 1;
        }
    }

    //Тело окна: PANEL 9-slice (рамка 3px тайла: outline + фаска + клиентская область)
    ugui_nine(c, atlas, 0, 80, 16, 16, 3, x + 1, y + 1 + UGUI_TITLE_H, w - 2, h - 2 - UGUI_TITLE_H);
}

void ugui_button(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                 int32_t x, int32_t y, int32_t w, int32_t h,
                 const char *label, int state)
{
    if (!c || !atlas || w < 4 || h < 4) return;

    //База: BTN_PLAIN 12x12 9-slice
    ugui_nine(c, atlas, 20, 156, 12, 12, 3, x, y, w, h);

    if (state == UGUI_STATE_PRESS)
    {
        //Вдавленный вид: Бевел инвертируется (как в pressed-строке атласа):
        //тёмная кромка сверху-слева, светлая снизу-справа
        ugui_fill_rect(c, x + 1, y + 1, w - 2, 1, UGUI_C_OUTLINE);
        ugui_fill_rect(c, x + 1, y + 1, 1, h - 2, UGUI_C_OUTLINE);
        ugui_fill_rect(c, x + 1, y + h - 2, w - 2, 1, 0x00ECECEC);   //C
        ugui_fill_rect(c, x + w - 2, y + 1, 1, h - 2, 0x00ECECEC);
    }

    if (label)
    {
        int32_t tw = ugui_text_width(label);
        int32_t tx = x + (w - tw) / 2;
        int32_t ty = y + (h - 8) / 2;
        if (state == UGUI_STATE_PRESS) { tx++; ty++; }   //сдвиг глифов, как в атласе
        ugui_text(c, tx, ty, label, UGUI_C_TEXT);
    }
}

void ugui_edit(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
               int32_t x, int32_t y, int32_t w, int32_t h,
               const char *text, uint32_t caret_glyph, int focused, int password)
{
    if (!c || !atlas || w < 6 || h < 8) return;
    ugui_nine(c, atlas, 0, 128, 16, 16, 3, x, y, w, h);

    //Текст с клипом внутрь поля (отступ 3px)
    ugui_set_clip(c, x + 3, y + 2, w - 6, h - 4);
    int32_t tx = x + 4;
    int32_t ty = y + (h - 8) / 2;
    if (text && text[0] != '\0')
    {
        if (password)
        {
            //Маскировка: Глиф '*' на каждый видимый символ
            uint32_t n = ugui_utf8_len(text);
            char stars[64];
            if (n > 63) n = 63;
            for (uint32_t i = 0; i < n; i++) stars[i] = '*';
            stars[n] = '\0';
            ugui_text(c, tx, ty, stars, UGUI_C_TEXT);
        }
        else
        {
            ugui_text(c, tx, ty, text, UGUI_C_TEXT);
        }
    }

    //Каретка: Мигающий вертикальный штрих после caret_glyph глифов
    if (focused)
    {
        uint32_t tick = get_ticks();
        if (((tick / 20) & 1u) == 0u)
        {
            uint32_t vis = text ? ugui_utf8_len(text) : 0;
            if (caret_glyph > vis) caret_glyph = vis;
            int32_t cx = tx + (int32_t)caret_glyph * 8;
            ugui_fill_rect(c, cx, ty, 1, 8, UGUI_C_TEXT);
        }
    }
    ugui_reset_clip(c);
}

void ugui_label(ugui_canvas_t *c, int32_t x, int32_t y, const char *text, uint32_t color)
{
    if (!c) return;
    ugui_text(c, x, y, text, color);
}

void ugui_checkbox(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                   int32_t x, int32_t y, int state)
{
    if (!c || !atlas) return;
    int sx = (state == 0) ? 0 : ((state == 1) ? 12 : 24);
    ugui_tile(c, atlas, sx, 144, 12, 12, x, y);
}

ugui_rect_t ugui_scrollbar(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                           int32_t x, int32_t y, int32_t w, int32_t h,
                           int vertical, uint32_t value, uint32_t maximum)
{
    ugui_rect_t thumb = { 0, 0, 0, 0 };
    if (!c || !atlas || w <= 0 || h <= 0) return thumb;

    //Жёлоб по всей длине
    if (vertical)
    {
        ugui_nine(c, atlas, 0, 112, 16, 16, 3, x, y, w, h);
    }
    else
    {
        ugui_nine(c, atlas, 0, 112, 16, 16, 3, x, y, w, h);
    }

    //Стрелки по концам (12x12), если длина позволяет
    int32_t arrow = 12;
    if ((vertical ? h : w) > arrow * 2 + 24)
    {
        if (vertical)
        {
            ugui_tile(c, atlas, 32, 156, 12, 12, x + (w - 12) / 2, y + 1);            //вверх
            ugui_tile(c, atlas, 44, 156, 12, 12, x + (w - 12) / 2, y + h - 13);       //вниз
        }
        else
        {
            ugui_tile(c, atlas, 56, 156, 12, 12, x + 1, y + (h - 12) / 2);            //влево
            ugui_tile(c, atlas, 68, 156, 12, 12, x + w - 13, y + (h - 12) / 2);       //вправо
        }
    }

    //Бегунок BTN_PLAIN: Длина = треть трека (минимум 12), позиция по value/maximum
    int32_t track = (vertical ? h : w) - 2;
    int32_t tl = track / 3;
    if (tl < 12) tl = 12;
    if (tl > track) tl = track;
    int32_t travel = track - tl;
    int32_t off = 1;
    if (maximum > 0)
    {
        //value может быть больше maximum - кламп
        uint32_t v = (value > maximum) ? maximum : value;
        //off = 1 + travel*v/maximum.
        //Деление 64/32 без libgcc: Простое деление в столбик через сдвиги
        uint64_t num = (uint64_t)v * (uint32_t)travel;
        uint64_t quot = 0, rem = 0;
        for (int i = 63; i >= 0; i--)
        {
            rem = (rem << 1) | ((num >> i) & 1u);
            if (rem >= (uint64_t)maximum)
            {
                rem -= (uint64_t)maximum;
                quot |= (uint64_t)1 << i;
            }
        }
        off = 1 + (int32_t)quot;
    }

    if (vertical)
    {
        thumb.x = x + (w - 12) / 2;
        thumb.y = y + off;
        thumb.w = 12;
        thumb.h = tl;
    }
    else
    {
        thumb.x = x + off;
        thumb.y = y + (h - 12) / 2;
        thumb.w = tl;
        thumb.h = 12;
    }
    ugui_nine(c, atlas, 20, 156, 12, 12, 3, thumb.x, thumb.y, thumb.w, thumb.h);
    return thumb;
}

//================= Курсор =================

//Горячие точки курсоров (внутри ячейки 24x24)
static const int32_t cursor_hot[9][2] =
{
    { 0, 0 },     //ARROW: острие глифа в пикселе (0,0) ячейки (см. wmcursors.png)
    { 11, 11 },   //IBEAM
    { 11, 11 },   //WATCH
    { 11, 11 },   //MOVE
    { 11, 11 },   //RESIZE_V
    { 11, 11 },   //RESIZE_H
    { 11, 11 },   //RESIZE_NWSE
    { 11, 11 },   //RESIZE_NESW
    { 11, 11 },   //PROHIBIT
};

void ugui_cursor_draw(ugui_canvas_t *c, const ugui_atlas_img_t *cursors,
                      uint32_t id, int32_t mx, int32_t my)
{
    if (!c || !cursors || !cursors->img || id > 8) return;
    int32_t cx = (int32_t)id % 5;
    int32_t cy = (int32_t)id / 5;
    int32_t sx = cx * 24;
    int32_t sy = cy * 24;
    int32_t dx = mx - cursor_hot[id][0];
    int32_t dy = my - cursor_hot[id][1];
    ugui_tile(c, cursors, sx, sy, 24, 24, dx, dy);
}

//--- Оверлей с запоминанием фона ---

//Фон под курсором: Канвас обязан оставаться чистым, поэтому перед рисованием
//курсора запоминаем прямоугольник 26x26, при стирании возвращаем
#define CUR_BAK_SIZE 26
static uint8_t  g_cur_bak[CUR_BAK_SIZE * CUR_BAK_SIZE * 4];
static int32_t  g_cur_x = 0, g_cur_y = 0;
static uint32_t g_cur_id = 0;
static int      g_cur_shown = 0;

void ugui_cursor_reset(void)
{
    g_cur_shown = 0;
}

//Стереть курсор (вернуть фон в канвас) - без блита на экран.
void ugui_cursor_erase(ugui_canvas_t *c)
{
    if (!g_cur_shown || !c || !c->pix) return;
    int32_t x = g_cur_x - cursor_hot[g_cur_id][0];
    int32_t y = g_cur_y - cursor_hot[g_cur_id][1];
    for (int32_t yy = 0; yy < CUR_BAK_SIZE; yy++)
    {
        int32_t ty = y + yy;
        if (ty < 0 || ty >= (int32_t)c->h) continue;
        for (int32_t xx = 0; xx < CUR_BAK_SIZE; xx++)
        {
            int32_t tx = x + xx;
            if (tx < 0 || tx >= (int32_t)c->w) continue;
            memcpy(c->pix + ((size_t)ty * c->w + tx) * c->cpp,
                   &g_cur_bak[(size_t)(yy * CUR_BAK_SIZE + xx) * 4], c->cpp);
        }
    }
    g_cur_shown = 0;
}

//Запомнить фон и нарисовать курсор в новом месте - без блита.
void ugui_cursor_paint(ugui_canvas_t *c, const ugui_atlas_img_t *cursors,
                       uint32_t id, int32_t mx, int32_t my)
{
    if (!c || !c->pix) return;
    int32_t x = mx - cursor_hot[id][0];
    int32_t y = my - cursor_hot[id][1];

    //Запомнить фон (только пиксели внутри канваса; вне - мусор, не используется)
    for (int32_t yy = 0; yy < CUR_BAK_SIZE; yy++)
    {
        int32_t ty = y + yy;
        bool row_ok = (ty >= 0 && ty < (int32_t)c->h);
        for (int32_t xx = 0; xx < CUR_BAK_SIZE; xx++)
        {
            int32_t tx = x + xx;
            uint8_t *dst = &g_cur_bak[(size_t)(yy * CUR_BAK_SIZE + xx) * 4];
            if (row_ok && tx >= 0 && tx < (int32_t)c->w)
            {
                memcpy(dst, c->pix + ((size_t)ty * c->w + tx) * c->cpp, c->cpp);
            }
        }
    }

    ugui_cursor_draw(c, cursors, id, mx, my);
    g_cur_x = mx;
    g_cur_y = my;
    g_cur_id = id;
    g_cur_shown = 1;
}

//Прямоугольник курсора на экране (для точечного блита и проверки пересечений)
void ugui_cursor_screen_rect(int32_t mx, int32_t my, uint32_t id,
                             int32_t *rx, int32_t *ry, int32_t *rw, int32_t *rh,
                             const ugui_canvas_t *c)
{
    int32_t x = mx - cursor_hot[id][0];
    int32_t y = my - cursor_hot[id][1];
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + CUR_BAK_SIZE > (int32_t)c->w) x = (int32_t)c->w - CUR_BAK_SIZE;
    if (y + CUR_BAK_SIZE > (int32_t)c->h) y = (int32_t)c->h - CUR_BAK_SIZE;
    *rx = x; *ry = y; *rw = CUR_BAK_SIZE; *rh = CUR_BAK_SIZE;
}

//Прямоугольник нарисованного в канвасе курсора (для блит-планов приложений).
//Возвращает 1 и заполняет прямоугольник, если курсор сейчас нарисован, 0 - нет
int ugui_cursor_current_rect(const ugui_canvas_t *c,
                             int32_t *rx, int32_t *ry, int32_t *rw, int32_t *rh)
{
    if (!c || !g_cur_shown) return 0;
    ugui_cursor_screen_rect(g_cur_x, g_cur_y, g_cur_id, rx, ry, rw, rh, c);
    return 1;
}

void ugui_cursor_update(ugui_canvas_t *c, const ugui_atlas_img_t *cursors,
                        uint32_t id, int32_t mx, int32_t my)
{
    if (!c || !c->pix || !cursors) return;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    if (mx >= (int32_t)c->w) mx = (int32_t)c->w - 1;
    if (my >= (int32_t)c->h) my = (int32_t)c->h - 1;

    if (g_cur_shown)
    {
        if (g_cur_id == id && g_cur_x == mx && g_cur_y == my) return;   //без изменений

        //Один блит на объединение старого и нового прямоугольников курсора
        int32_t ox, oy, ow, oh, nx, ny, nw, nh;
        ugui_cursor_screen_rect(g_cur_x, g_cur_y, g_cur_id, &ox, &oy, &ow, &oh, c);
        ugui_cursor_erase(c);
        ugui_cursor_paint(c, cursors, id, mx, my);
        ugui_cursor_screen_rect(mx, my, id, &nx, &ny, &nw, &nh, c);

        int32_t ux = (ox < nx) ? ox : nx;
        int32_t uy = (oy < ny) ? oy : ny;
        int32_t ur = (ox + ow > nx + nw) ? ox + ow : nx + nw;
        int32_t ub = (oy + oh > ny + nh) ? oy + oh : ny + nh;
        ugui_blit_region(c, ux, uy, ur - ux, ub - uy);
    }
    else
    {
        //После полной перерисовки просто нарисовать
        ugui_cursor_paint(c, cursors, id, mx, my);
        int32_t rx, ry, rw, rh;
        ugui_cursor_screen_rect(mx, my, id, &rx, &ry, &rw, &rh, c);
        ugui_blit_region(c, rx, ry, rw, rh);
    }
}
