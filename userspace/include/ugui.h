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

//ugui.h — библиотека отрисовки оконного интерфейса SefetOS (подобие gtk).
//
//Принципы:
//- Клиент рисует своё окно целиком в пользовательский канвас (malloc-буфер
//  в нативном формате экрана: 16bpp RGB565, 24bpp или 32bpp),
//  затем выкладывает его на экран через SYS_FB_BLIT.
//  Композитинг нескольких окон - задача оконного менеджера chorus, канвас каждого приложения
//  для этого и есть "картинка окна".
//- Все элементы интерфейса берутся из атласа PNG (/config/wm/config.cfg, ключ atlas).
//  Смена атласа - по сути смена темы рабочего стола.
//  Курсоры - отдельный атлас PNG (ключ cursors), ячейки 24x24.
//- Шрифт - общий с ядром модуль vga-8x8 (font_data.c компилируется в userspace как
//  u_font_data_elf.o), текст рисуется в канвас, поэтому  виджет с текстом полностью живет
//  в пользовательской памяти.

//Раскладка атласа элементов (wmatlas.png, 80x178) - фиксирована:
//  TITLEBAR    (0,0)    24x19   синяя полоса заголовка окна (стиль как в IRIX)
//  GRIP        (0,19)   24x19   уголок-ручка изменения размера (пустой центр)
//  BTN_CLOSE   (0,38)   14x14   кнопка окна close, 3 состояния
//  BTN_MIN     (14,38)  14x14   кнопка окна minimize, 3 состояния
//  BTN_MAX     (28,38)  14x14   кнопка окна maximize, 3 состояния
//  PANEL       (0,80)   16x16   светлая выпуклая панель (фон окна)
//  PANEL_LIGHT (0,96)   16x16   почти белая панель
//  TROUGH      (0,112)  16x16   скроллбар
//  FIELD       (0,128)  16x16   белое поле ввода (edit)
//  CHECK_OFF   (0,144)  12x12   переключатель выключен
//  CHECK_ON    (12,144) 12x12   включен (черная галочка)
//  CHECK_ON_DIS(24,144) 12x12   включен и недоступен (серая галочка)
//  VTHUMB      (0,156)  8x12    бегунок вертикального скроллбара
//  HTHUMB      (8,156)  11x8    бегунок горизонтального скроллбара
//  BTN_PLAIN   (20,156) 12x12   кнопка без глифа (бегунок/базовая кнопка)
//  ARROW_UP    (32,156) 12x12   стрелка вверх
//  ARROW_DOWN  (44,156) 12x12   стрелка вниз
//  ARROW_LEFT  (56,156) 12x12   стрелка влево
//  ARROW_RIGHT (68,156) 12x12   стрелка вправо
//Строки-состояния кнопок окна: normal y=38, hover y=52, pressed y=66 (шаг 14).
//
//Раскладка атласа курсоров (wmcursors.png, 120x48, ячейки 24x24):
//  0 стрелка, 1 I-beam, 2 часы (занят), 3 move, 4 resize вертикаль,
//  5 resize горизонталь, 6 resize NW-SE, 7 resize NE-SW, 8 запрет.

#ifndef UGUI_H
#define UGUI_H

#include <stdint.h>
#include <stdbool.h>


//Цвета схемы (совпадают с атласом)
#define UGUI_C_OUTLINE   0x002A2E34   //A (42,46,52) - рамки
#define UGUI_C_TEXT      0x00242830   //H (36,40,48) - глифы кнопок
#define UGUI_C_TITLE     0x00FFFFFF   //заголовок окна
#define UGUI_C_TITLE_DIM 0x00C8CCD4   //заголовок неактивного окна
#define UGUI_C_TITLE_SHAD 0x001C2838  //тень заголовка (kload_screen.h C_TITLE_SHAD)

//Размеры декора окна
#define UGUI_TITLE_H     18           //полоса заголовка окна (строки 1..18 тайла)
#define UGUI_WBTN_SIZE   14           //кнопки окна 14x14


//================= Канвас =================

//Канвас 32bpp, 24bpp или 16bpp (cpp = 4, 3 или 2 байта на пиксель),
//порядок байт пикселя B,G,R(,A) - как на экране и как декодирует uimage (у атласов всегда 4).
//Для 16bpp пиксель - uint16 LE RGB565 (R в битах 15..11, G 10..5, B 4..0)
//pitch равен w*cpp (без паддинга) - полноширинные регионы выкладываются на экран без
//промежуточного буфера.
//cpp берется из get_fb_info (bpp/8)
typedef struct
{
    uint32_t w, h;
    uint32_t cpp;                //байт на пиксель: 4 (32bpp), 3 (24bpp) или 2 (16bpp)
    uint8_t *pix;                //malloc(w*h*cpp) или внешняя память (attach)
    int      owns_pix;           //1 = pix выделен malloc'ом (free в canvas_free),
                                 //0 = внешняя память (общая память GUI-слота)
} ugui_canvas_t;

//Создать/уничтожить канвас. cpp = 4 (32bpp), 3 (24bpp) или 2 (16bpp). 0 = успех
int  ugui_canvas_init(ugui_canvas_t *c, uint32_t w, uint32_t h, uint32_t cpp);
//Привязать канвас к внешней памяти (общая память GUI-слота, utty_win_shm):
//ugui рисует прямо в нее, canvas_free пиксели не освобождает.
//0 = успех
int  ugui_canvas_attach(ugui_canvas_t *c, uint32_t w, uint32_t h,uint32_t cpp, uint8_t *pix);
void ugui_canvas_free(ugui_canvas_t *c);

//Прямоугольник клипа канваса (все примитивы его учитывают).
//ugui_reset_clip возвращает клип "весь канвас"
void ugui_set_clip(ugui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h);
void ugui_reset_clip(ugui_canvas_t *c);

//================= Примитивы =================

//Заливка прямоугольника цветом 0x00RRGGBB (без альфы - непрозрачно)
void ugui_fill_rect(ugui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);

//Вертикальный градиент от color_top к color_bottom по всей ширине канваса
void ugui_fill_gradient_v(ugui_canvas_t *c, uint32_t color_top, uint32_t color_bottom);

//Выложить регион канваса на экран (SYS_FB_BLIT).
//Полноширинный регион (x==0, w==c->w) идет напрямую, иначе через staging
void ugui_blit_region(ugui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h);

//================= Атласы =================

//Загруженный атлас: Полный PNG в B,G,R,A + размеры
typedef struct
{
    uint8_t *img;
    uint32_t w, h;
} ugui_atlas_img_t;

//Загрузить атлас элементов в нативном размере (1:1, альфа сохраняется).
//Путь берется из /config/wm/config.cfg {wm} atlas= (или дефолт).
//0 = успех
int  ugui_atlas_load(const char *path, ugui_atlas_img_t *out);
//Загрузить атлас курсоров. 0 = успех
int  ugui_cursors_load(const char *path, ugui_atlas_img_t *out);
void ugui_atlas_free(ugui_atlas_img_t *a);

//Копировать тайл атласа 1:1 (с альфой) в канвас. Пустые (alpha=0) пиксели не трогает
void ugui_tile(ugui_canvas_t *c, const ugui_atlas_img_t *a,
               int32_t sx, int32_t sy, int32_t sw, int32_t sh,
               int32_t dx, int32_t dy);

//Тайловая заливка (2D) области канваса фрагментом атласа с альфой
void ugui_tile_fill(ugui_canvas_t *c, const ugui_atlas_img_t *a,
                    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                    int32_t dx, int32_t dy, int32_t dw, int32_t dh);

//9-slice: края фрагмента атласа (рамка border пикселей) копируются,
//центр тайлится. Так PANEL/TROUGH/FIELD/BTN_PLAIN растягиваются в любой размер
void ugui_nine(ugui_canvas_t *c, const ugui_atlas_img_t *a,
               int32_t sx, int32_t sy, int32_t sw, int32_t sh, uint32_t border,
               int32_t dx, int32_t dy, int32_t dw, int32_t dh);

//================= Текст =================
//Шрифт vga-8x8, общий с ядром (font_data.c). Строки - UTF-8.
//8 пикселей на глиф, высота 8

//Нарисовать UTF-8 строку в канвас (с клипом). Возвращает ширину в пикселях
int32_t ugui_text(ugui_canvas_t *c, int32_t x, int32_t y, const char *utf8, uint32_t color);
//Видимая длина UTF-8 строки в глифах (не байтах!)
uint32_t ugui_utf8_len(const char *utf8);
//Ширина строки в пикселях (8 на глиф)
int32_t ugui_text_width(const char *utf8);

//Редактирование буфера UTF-8 по глифной позиции каретки (для edit-полей):
//вставить codepoint перед кареткой (0 = успех, -1 = нет места)
int  ugui_edit_insert(char *buf, uint32_t max_bytes, uint32_t *caret_glyph, uint32_t cp);
//Backspace: удалить глиф перед кареткой (0 = успех, -1 = удалять нечего)
int  ugui_edit_backspace(char *buf, uint32_t *caret_glyph);

//================= Виджеты =================

//Флаги декора окна
#define UGUI_BTN_CLOSE  0x1
#define UGUI_BTN_MIN    0x2
#define UGUI_BTN_MAX    0x4

//Прямоугольник кнопки окна (для хит-теста)
typedef struct
{
    int32_t x, y, w, h;
} ugui_rect_t;

//Состояния кнопок
#define UGUI_STATE_NORMAL 0
#define UGUI_STATE_HOVER  1
#define UGUI_STATE_PRESS  2

//Окно с заголовком в стиле IRIX:
//Рамка 1px, заголовок из атласа (18px),
//тело - PANEL 9-slice.
//title - UTF-8 строка в заголовке (или NULL).
//btns - массив на 3 прямоугольника (close/min/max), заполняется для включенных флагов,
//для выключенных - нули. Может быть NULL.
//focused управляет цветом текста заголовка (синий атлас один и тот же,
//не-фокус отличаем приглушенным текстом)
void ugui_window(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                 int32_t x, int32_t y, int32_t w, int32_t h,
                 const char *title, uint32_t flags, int focused,
                 ugui_rect_t *btns);

//Кнопка с текстом (BTN_PLAIN 9-slice). state: UGUI_STATE_*
void ugui_button(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                 int32_t x, int32_t y, int32_t w, int32_t h,
                 const char *label, int state);

//Поле ввода: FIELD 9-slice, текст, каретка (мигает по get_ticks),
//password != 0 - вместо текста '*'. text - UTF-8, caret_glyph - позиция в глифах
void ugui_edit(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
               int32_t x, int32_t y, int32_t w, int32_t h,
               const char *text, uint32_t caret_glyph, int focused, int password);

//Подпись (просто текст)
void ugui_label(ugui_canvas_t *c, int32_t x, int32_t y, const char *text, uint32_t color);

//Переключатель: state 0 = выключен, 1 = включен, 2 = включен и недоступен
void ugui_checkbox(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                   int32_t x, int32_t y, int state);

//Скроллбар (вертикальный vertical!=0, иначе горизонтальный):
//жёлоб TROUGH, бегунок из BTN_PLAIN, стрелки по концам.
//value/maximum задают положение бегунка.
//thumb_px - размер бегунка в пикселях
//(0 = автоматический -  треть длины). Возвращает прямоугольник бегунка
ugui_rect_t ugui_scrollbar(ugui_canvas_t *c, const ugui_atlas_img_t *atlas,
                           int32_t x, int32_t y, int32_t w, int32_t h,
                           int vertical, uint32_t value, uint32_t maximum);

//================= Курсор =================

//Индексы курсоров в атласе (порядок фиксирован)
#define UGUI_CURSOR_ARROW    0
#define UGUI_CURSOR_IBEAM    1
#define UGUI_CURSOR_WATCH    2
#define UGUI_CURSOR_MOVE     3
#define UGUI_CURSOR_RESIZE_V 4
#define UGUI_CURSOR_RESIZE_H 5
#define UGUI_CURSOR_RESIZE_NWSE 6
#define UGUI_CURSOR_RESIZE_NESW 7
#define UGUI_CURSOR_PROHIBIT 8

//Нарисовать курсор с альфой в канвас.
//Горячая точка из фиксированной таблицы u_mouse_get координаты и так указывают на горячую точку
void ugui_cursor_draw(ugui_canvas_t *c, const ugui_atlas_img_t *cursors,
                      uint32_t id, int32_t mx, int32_t my);

//Курсорный оверлей с запоминанием фона:
//Вызывать на каждом изменении позиции/типа курсора.
//После полной перерисовки канваса вызывать ugui_cursor_reset (фон протух)
void ugui_cursor_update(ugui_canvas_t *c, const ugui_atlas_img_t *cursors,
                        uint32_t id, int32_t mx, int32_t my);
void ugui_cursor_reset(void);

//Низкоуровневый курсор для приложений, собирающих блиты сами (glogin, chorus):
//erase - вернуть фон в канвас, paint - запомнить новый фон и нарисовать курсор
//в канвас (оба без блита на экран), screen_rect - прямоугольник курсора на экране.
//Схема частичной перерисовки: erase -> перерисовать виджеты -> paint -> блит регионов
void ugui_cursor_erase(ugui_canvas_t *c);
void ugui_cursor_paint(ugui_canvas_t *c, const ugui_atlas_img_t *cursors,
                       uint32_t id, int32_t mx, int32_t my);
void ugui_cursor_screen_rect(int32_t mx, int32_t my, uint32_t id,
                             int32_t *rx, int32_t *ry, int32_t *rw, int32_t *rh,
                             const ugui_canvas_t *c);
//Прямоугольник нарисованного в канвасе курсора. 1 = нарисован, 0 = нет
int  ugui_cursor_current_rect(const ugui_canvas_t *c,
                              int32_t *rx, int32_t *ry, int32_t *rw, int32_t *rh);

#endif
