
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

#ifndef FM_UI_H
#define FM_UI_H


// ============================================================
// Палитра ноутбука GRiD (Compass / GRiDCASE):
// Обычный текст - оранжевый на чёрном,
// подсвеченный - чёрный на оранжевых блоках.
// Цвет задается напрямую (0x00RRGGBB через SGR 38;2/48;2):
// ============================================================
#define FM_RGB(r,g,b) (0x00000000u | ((r) << 16) | ((g) << 8) | (b))

#define GRID_AMBER       FM_RGB(255,176,  0)  // основной оранжевый
#define GRID_AMBER_HI    FM_RGB(255,212, 72)  // каталоги (ярче — аналог "жирного")
#define GRID_AMBER_DIM   FM_RGB(196,128,  0)  // рамки и вторичные элементы
#define GRID_AMBER_TRACK FM_RGB(104, 66,  0)  // трек скроллбара (едва заметный)

#define FM_BG          FM_RGB(  0,  0,  0)  // фон панелей — чёрный
#define FM_FG          GRID_AMBER           // базовый текст на панели
#define FM_BRDR_FG     GRID_AMBER_DIM       // рамка
#define FM_TITLE_FG    GRID_AMBER           // путь в заголовке
#define FM_DIR_FG      GRID_AMBER_HI        // каталоги
#define FM_FILE_FG     GRID_AMBER           // файлы
#define FM_SEL_FG      FM_RGB(  0,  0,  0)  // выделенная строка (текст) — чёрный
#define FM_SEL_BG      GRID_AMBER           // выделенная строка (блок) — оранжевый
#define FM_STATUS_FG   FM_RGB(  0,  0,  0)  // статус-бар — чёрный на оранжевом блоке
#define FM_STATUS_BG   GRID_AMBER
#define FM_HELP_FG     GRID_AMBER           // нижняя подсказка - оранжевый на чёрном
#define FM_HELP_BG     FM_RGB(  0,  0,  0)
#define FM_SB_THUMB_FG GRID_AMBER           // бегунок скроллбара
#define FM_SB_TRACK_FG GRID_AMBER_TRACK     // трек скроллбара (сливается с фоном)


// ============================================================
// Псевдографика (U+2500..U+2518, Block: Box Drawing)
// Все глифы занимают ровно 1 знакоместо; в UTF-8 — 3 байта.
// Если на каком-то шрифте их вдруг нет — определите FM_ASCII_BOX,
// и рамки вернутся к проверенному "+-|".
// ============================================================
//#define FM_ASCII_BOX 1

#ifdef FM_ASCII_BOX
  #define BOX_TL "+"
  #define BOX_TR "+"
  #define BOX_BL "+"
  #define BOX_BR "+"
  #define BOX_H  "-"
  #define BOX_V  "|"
  #define BOX_THUMB " "
  #define BOX_TRACK " "
#else
  #define BOX_TL "\xE2\x94\x8C"   // ┌
  #define BOX_TR "\xE2\x94\x90"   // ┐
  #define BOX_BL "\xE2\x94\x94"   // └
  #define BOX_BR "\xE2\x94\x98"   // ┘
  #define BOX_H  "\xE2\x94\x80"   // ─
  #define BOX_V  "\xE2\x94\x82"   // │
  #define BOX_THUMB "\xE2\x96\x88" // █ (U+2588, есть в шрифте — thoth)
  #define BOX_TRACK "\xE2\x96\x91" // ░ (U+2591, "светлый")
#endif

// -------- UI-примитив (fm_ui.c) --------
void ui_init(void);
void ui_shutdown(void);
void ui_begin_frame(void);
void ui_end_frame(void);
void ui_goto(int x, int y);
void ui_color(int fg, int bg, int bold);
void ui_color_rgb(unsigned fg, unsigned bg);
void ui_reset_color(void);
void ui_inverse(void);
void ui_puts(const char *s);
void ui_putc(char c);
void ui_pad(int count);
void ui_putn(const char *s, int max);
void ui_putn_eol(const char *s, int max);
void ui_clear_eol(void);

#endif  //FM_UI_H
