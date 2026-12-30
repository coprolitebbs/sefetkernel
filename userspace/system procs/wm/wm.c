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

//wm.c - оконный менеджер SefetOS с тайлинг на манер tmux для маломощных ПК
//
//"Ядро - механизм, WM - логика и композинг":
//Ядро ведет слоты tty (сетки ячеек, прямоугольники перерисовки, фокус клавиатуры).
//WM решает, как раскладывать окна, рисует рамки и статус-бар своими примитивами
//(SYS_GR_PRIM/SYS_DRAW_STRING), а содержимое терминалов переносит на экран
//через WM_OP_TTY_BLIT (растеризация сетки силами ядра по координатам WM).

//Хоткеи (глобальные, через таблицу ядра, работают всегда - клавиатура
//из ринга tty WM):
//  F2 - новое окно (shell из конфига)
//  F3 - закрыть окно с процессами
//  F5 - следующий focused
//
//Реестр окон, z-порядок (в тайлинге - порядок стека), раскладка в памяти WM.

#include "../../include/ustd.h"
#include "../../include/umemory.h"
#include "../../include/uconfig.h"
#include "../../include/uimage.h"
#include "../../include/ugraph.h"
#include "../../include/utty.h"
#include "../../include/uproc.h"
#include "../../include/syscall.h"
#include "../../include/fileattrs.h"

//Строковые функции из lib.c
#include <stddef.h>
void *memset(void *s, int c, size_t n);
int strcmp(const char *a, const char *b);
char *strcpy(char *dest, const char *src);

img_loading_struct_t loading;

uint32_t loading_pos = 0;
float loading_delim_f = 0.f;

uint32_t loading_screen_start_pos = 0;
uint32_t loading_screen_end_pos = 0;
uint32_t loading_screen_pos = 0;
uint32_t loading_screen_y = 0;
uint32_t loading_screen_delim = 0;

//=== Конфигурация внешнего вида (дефолты, переопределяется config.cfg) ===

#define WM_CFG_PATH        "/config/wm/config.cfg"
#define WM_DEFAULT_SHELL   "/bin/sekhmet.elf"

static uint32_t cfg_color_fill      = 0x00000000;  //заливка прозрачных ячеек и фона окна
static uint32_t cfg_color_frame     = 0x00555555;  //рамка неактивного окна
static uint32_t cfg_color_frame_cur = 0x0033AA33;  //рамка focused-окна
static uint32_t cfg_color_bar_bg    = 0x00181818;  //статус-бар
static uint32_t cfg_color_bar_fg    = 0x00FFFFFF;  //текст статус-бара

//=== Состояние WM ===

//Окно = открытый слот tty + процесс в нем + место в раскладке.
//Раскладка тайлинга: Вертикальный стек используемых окон над статус-баром
typedef struct
{
    int      used;
    uint32_t tty_id;
    uint32_t pid;
    char     name[16];
    uint32_t last_gen;         //последняя версия изменений сетки
    //Прямоугольник окна (пересчитывается recompute_layout)
    uint32_t x, y, w, h;
    uint32_t view_cols, view_rows;   //размер вьюпорта в ячейках
} wm_win_t;

#define WM_MAX_WINDOWS 5              //TTY_TERMINALS_COUNT-1 (include-kernel/kconsole.h):
                                      //слоты окон 1..5, слот 0 - системная консоль
static wm_win_t wins[WM_MAX_WINDOWS];          //индекс = слот tty - 1
static int focused = -1;                       //индекс в wins

static uint32_t scr_w = 1024, scr_h = 768;     //экран в пикселях
static uint32_t bar_h = 8;                     //статус-бар (высота ячейки, уточнится)

//=== Хоткеи (scancode set 1, type=1 - нажатие) ===
#define WM_KBD_PRESS     1
#define WM_KEY_F2        0x3C
#define WM_KEY_F3        0x3D
#define WM_KEY_F5        0x3F

//=== Утилиты ===

static const char *wm_basename(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++)
    {
        if (*p == '/') base = p + 1;
    }
    return base;
}

//Примитив через SYS_GR_PRIM: int32[6] параметров
static void wm_fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    int32_t p[6] = { x, y, w, h, (int32_t)color, 0 };
    u_gr_prim(GR_PRIM_FILL_RECT, p);
}

static void wm_fill_screen(uint32_t color)
{
    __asm__ __volatile__("int $0x80" : : "a"(SYS_FILL_SCREEN), "b"(color) : "memory");
}

//=== Рамки и статус-бар (своя "библиотека обрамления") ===

static void wm_draw_frame(const wm_win_t *w, int is_focused)
{
    uint32_t color = is_focused ? cfg_color_frame_cur : cfg_color_frame;
    //Рамка 1px внутри краев окна
    wm_fill_rect((int32_t)w->x, (int32_t)w->y, (int32_t)w->w, 1, color);
    wm_fill_rect((int32_t)w->x, (int32_t)(w->y + w->h - 1), (int32_t)w->w, 1, color);
    wm_fill_rect((int32_t)w->x, (int32_t)w->y, 1, (int32_t)w->h, color);
    wm_fill_rect((int32_t)(w->x + w->w - 1), (int32_t)w->y, 1, (int32_t)w->h, color);
}

static void wm_draw_status_bar(void)
{
    wm_fill_rect(0, (int32_t)(scr_h - bar_h), (int32_t)scr_w, (int32_t)bar_h, cfg_color_bar_bg);

    char bar[160];
    int n = 0;
    const char *hint = "F2:new F3:close F5:next | ";
    while (*hint && n < (int)sizeof(bar) - 1) bar[n++] = *hint++;
    bar[n++] = '[';
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        if (!wins[i].used) continue;
        if (n >= (int)sizeof(bar) - 8) break;
        const char *nm = wins[i].name;
        while (*nm && n < (int)sizeof(bar) - 8) bar[n++] = *nm++;
        if (i == focused && n < (int)sizeof(bar) - 8) bar[n++] = '*';
        if (n < (int)sizeof(bar) - 8) bar[n++] = ' ';
    }
    bar[n++] = ']';
    bar[n] = '\0';
    u_draw_string(4, scr_h - bar_h, bar, cfg_color_bar_fg);
}

//=== Раскладка ===

static void recompute_layout(void)
{
    //Вертикальный стек используемых окон (по возрастанию слота) над статус-баром
    int count = 0;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        if (wins[i].used) count++;
    }
    if (count == 0) return;

    uint32_t area_h = (scr_h > bar_h) ? (scr_h - bar_h) : scr_h;
    uint32_t win_h = area_h / (uint32_t)count;
    if (win_h == 0) win_h = 1;

    uint32_t y = 0;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        if (!wins[i].used) continue;
        wm_win_t *w = &wins[i];
        w->x = 0;
        w->y = y;
        w->w = scr_w;
        w->h = (y + win_h <= area_h) ? win_h : (area_h > y ? area_h - y : 1);
        y += w->h;

        wm_tty_info_t info;
        if (utty_tty_query(w->tty_id, 0, &info) != WM_OK) continue;
        uint32_t cw = info.cell_w ? info.cell_w : 8;
        uint32_t ch = info.cell_h ? info.cell_h : 8;
        w->view_cols = w->w / cw;
        w->view_rows = w->h / ch;
        if (w->view_cols > info.cols) w->view_cols = info.cols;
        if (w->view_rows > info.rows) w->view_rows = info.rows;
    }
}

//=== Композинг ===
//Фон = wallpaper (SYS_FILL_SCREEN возвращает обои, если установлены) или цвет.
//Поверх - содержимое окон (блит сеток: Прозрачные ячейки возвращают обои) и рамки

static void draw_window_content(const wm_win_t *w)
{
    //Сплошную заливку прямоугольника окна не делаем (раньше здесь был
    //wm_fill_rect всего окна цветом cfg_color_fill - он затирал обои черным):
    //прозрачные ячейки blit сами возвращают обои (clear_tile ядра), а без обоев
    //заливаются cfg_color_fill. Вне вьюпорта (хвост окна, не кратный ячейке)
    //остается фон, наложенный wm_fill_screen, - обои или цвет заливки
    //Сетка терминала верхним левым срезом (вьюпорт окна)
    if (w->view_cols > 0 && w->view_rows > 0)
    {
        utty_tty_blit(w->tty_id, 0, 0, w->view_rows, w->view_cols,
                      w->x, w->y, cfg_color_fill);
    }
    wm_draw_frame(w, ((int)(w - wins)) == focused);
}

static void composite_all(void)
{
    recompute_layout();
    wm_fill_screen(cfg_color_fill);   //с обоями вернет обои, без них - зальет цветом
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        if (wins[i].used) draw_window_content(&wins[i]);
    }
    wm_draw_status_bar();
}

//=== Курсор focused-окна: Мигающий блок силами WM ===
//(в делегированном режиме ядро курсор не рисует - позиция приходит из WM_OP_TTY_QUERY)

static int      cur_shown  = 0;
static uint32_t cur_tty    = 0;
static uint32_t cur_x      = 0;
static uint32_t cur_y      = 0;
static uint32_t cur_cell_r = 0;
static uint32_t cur_cell_c = 0;

static void cursor_hide(void)
{
    if (!cur_shown) return;
    //Восстановить ячейку переблитом одного региона 1x1
    utty_tty_blit(cur_tty, cur_cell_r, cur_cell_c, 1, 1, cur_x, cur_y, cfg_color_fill);
    cur_shown = 0;
}

static void cursor_update(const wm_win_t *w, const wm_tty_info_t *info)
{
    uint32_t period = info->cursor_period ? info->cursor_period : 40;
    int want_on = ((info->tick_count / period) & 1u) == 0u ? 1 : 0;

    uint32_t cw = info->cell_w ? info->cell_w : 8;
    uint32_t ch = info->cell_h ? info->cell_h : 8;
    uint32_t x = w->x + info->cursor_col * cw;
    uint32_t y = w->y + info->cursor_row * ch;
    int inside = (info->cursor_col < w->view_cols && info->cursor_row < w->view_rows) ? 1 : 0;

    if (!want_on)
    {
        cursor_hide();
        return;
    }
    if (cur_shown && cur_tty == w->tty_id &&
            cur_cell_r == info->cursor_row && cur_cell_c == info->cursor_col)
    {
        return;   //уже нарисован там же
    }
    cursor_hide();
    if (!inside) return;
    wm_fill_rect((int32_t)x, (int32_t)y, (int32_t)cw, (int32_t)ch, info->fgcolor);
    cur_shown  = 1;
    cur_tty    = w->tty_id;
    cur_x      = x;
    cur_y      = y;
    cur_cell_r = info->cursor_row;
    cur_cell_c = info->cursor_col;
}

//=== Окна: Открыть/закрыть/фокус ===

static void focus_next(void)
{
    focused = -1;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
    {
        if (wins[i].used) { focused = i; break; }
    }
    if (focused >= 0)
    {
        utty_tty_set_focus(wins[focused].tty_id);
    }
    else
    {
        utty_tty_set_focus(0);
    }
}

static int open_window(const char *shell_path)
{
    int slot = utty_tty_open(WM_TTY_AUTO);
    if (slot < 0) return -1;

    int idx = slot - 1;
    if (idx < 0 || idx >= WM_MAX_WINDOWS)
    {
        utty_tty_close((uint32_t)slot);
        return -1;
    }

    int pid = utty_tty_spawn((uint32_t)slot, shell_path, NULL);
    if (pid < 0)
    {
        utty_tty_close((uint32_t)slot);
        return -1;
    }

    wm_win_t *w = &wins[idx];
    w->used   = 1;
    w->tty_id = (uint32_t)slot;
    w->pid    = (uint32_t)pid;
    w->last_gen = 0;
    const char *nm = wm_basename(shell_path);
    int i = 0;
    for (; nm[i] != '\0' && i < 15; i++) w->name[i] = nm[i];
    w->name[i] = '\0';

    focused = idx;
    utty_tty_set_focus((uint32_t)slot);
    return idx;
}

static void close_window(int idx)
{
    if (idx < 0 || idx >= WM_MAX_WINDOWS || !wins[idx].used) return;
    wm_win_t *w = &wins[idx];
    if (cur_shown && cur_tty == w->tty_id) cursor_hide();
    //Убить всю иерархию окна, затем закрыть слот.
    //Убитые (TERMINATED) задачи TTY_CLOSE не мешают - ядро считает их неживыми
    uproc_killtree(w->pid);
    utty_tty_close(w->tty_id);
    w->used = 0;
    focus_next();
}

//=== Wallpaper: WM - хозяин tty 0, фон ставит он (см. правило обоев) ===

//Загрузчик изображений требует структуру коллбэков прогресса.
//WM не рисует прогресс загрузки обоев (экран еще консольный), поэтому передаем заглушки.
//Но не memset(&loading, 0, ...):
//Все три поля - указатели функций, и декодер PNG/TGA вызывает их напрямую
static void wm_wp_start(uint32_t min_val, uint32_t max_val)
{
    //(void)min_val;
    //(void)max_val;
    if((max_val - min_val) == 0)
    {
        max_val = 1;
        min_val = 0;
    }
    loading_delim_f = 1.f /  (max_val - min_val);
    loading_pos = min_val;

    uint32_t cols,rows,cell_w,cell_h;
    u_get_console_geometry(&cols,&rows,&cell_w,&cell_h);
    printf("\n\n");
    u_get_console_pos(&loading_screen_start_pos,&loading_screen_y);
    //printf("\n");
    loading_screen_start_pos = 1;
    loading_screen_end_pos = cols - 2;
    loading_screen_pos = 1;
    printf("\033[%d;%dH[\033[%d;%dH]",loading_screen_y,loading_screen_start_pos,loading_screen_y,loading_screen_end_pos+1);
    loading_screen_start_pos+=2;
    loading_screen_delim = loading_screen_end_pos - loading_screen_start_pos - 2;
}

static void wm_wp_step(uint32_t current_point)
{
    //(void)current_point;
    uint32_t old_lp = loading_pos;
    loading_pos = current_point;

    uint32_t ocpr = (uint32_t)((loading_screen_delim * (loading_delim_f * old_lp))) + loading_screen_start_pos + 1;
    uint32_t cpr = (uint32_t)((loading_screen_delim * (loading_delim_f * current_point))) + loading_screen_start_pos + 1;
    for(uint32_t i = ocpr; i <= cpr; i++)
    {
        //printf("\033[%d;%dH%c",loading_screen_y,i,((i % 2) == 0) ? ((i % 3) == 0) ? 0x05 : 0x04 : 0x20);
        printf("\033[%d;%dH%c",loading_screen_y,i,((i % 2) == 0) ?  0xB0 : 0xB1);
    }
}

static void wm_wp_stop(void)
{
    printf("\n");
}

static void wm_load_wallpaper(const char *file, const char *flag)
{
    //Печать до регистрации идет в системную консоль tty 0 и видна на экране

    if (file[0] == '\0')
    {
        printf("wm: Wallpaper not set in config, background stays solid\n");
        return;
    }
    if (u_getttyid() != 0) return;   //обои ставит только хозяин tty 0

    uint32_t mode = 0;
    if (strcmp(flag, "tile") == 0) mode = 1;
    else if (strcmp(flag, "stretch") == 0) mode = 2;

    uint32_t pitch = 0, bpp = 0, w = 0, h = 0;
    get_fb_info(&pitch, &bpp, &w, &h);
    if (w == 0 || h == 0 || bpp == 0)
    {
        printf("wm: No framebuffer info, wallpaper skipped\n");
        return;
    }


    loading.start_loading_phase = wm_wp_start;
    loading.loading_page_step   = wm_wp_step;
    loading.stop_loading_phase  = wm_wp_stop;
    uint8_t *buf = load_image_to_buffer(file, w, h, bpp, pitch, mode, &loading);
    if (!buf)
    {
        printf("wm: Cannot load wallpaper %s\n", file);
        return;
    }

    int sw = set_wallpaper(buf, h * pitch);
    free(buf);
    if (sw == 0) clear_screen();

    //Снапшот в ядре установлен:
    //SYS_FILL_SCREEN возвращает обои, и при смерти WM консольный режим tty 0 продолжит на тех же обоях
}

//=== Конфиг ===

static void wm_load_config(char *shell_path, int shell_len,
                           char *wp_file, int wp_len, char *wp_flag, int wp_len2)
{
    cfg_file_t *cfg = cfg_open(WM_CFG_PATH, FS_OPEN_READ, true);
    if (!cfg) return;
    cfg_read_string(cfg, "wm", "shell", WM_DEFAULT_SHELL, shell_path, shell_len);
    cfg_read_string(cfg, "wm", "wallpaper", "", wp_file, wp_len);
    cfg_read_string(cfg, "wm", "wallpaper_flag", "stretch", wp_flag, wp_len2);
    cfg_color_frame     = cfg_read_hex(cfg, "wm", "frame_color", cfg_color_frame);
    cfg_color_frame_cur = cfg_read_hex(cfg, "wm", "frame_color_cur", cfg_color_frame_cur);
    cfg_color_bar_bg    = cfg_read_hex(cfg, "wm", "bar_bg", cfg_color_bar_bg);
    cfg_color_bar_fg    = cfg_read_hex(cfg, "wm", "bar_fg", cfg_color_bar_fg);
    cfg_close(cfg);
}

//=== Главный цикл ===

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    char shell_path[128];
    char wp_file[128];
    char wp_flag[32];
    memset(shell_path, 0, sizeof(shell_path));
    memset(wp_file, 0, sizeof(wp_file));
    memset(wp_flag, 0, sizeof(wp_flag));
    strcpy(shell_path, WM_DEFAULT_SHELL);

    for (int i = 0; i < WM_MAX_WINDOWS; i++) wins[i].used = 0;

    //Конфиг + обои (до регистрации - пока экран еще консольный, ошибки видны)
    wm_load_config(shell_path, sizeof(shell_path), wp_file, sizeof(wp_file),
                   wp_flag, sizeof(wp_flag));
    wm_load_wallpaper(wp_file, wp_flag);

    //Экран в пикселях
    uint32_t pitch = 0, bpp = 0;
    get_fb_info(&pitch, &bpp, &scr_w, &scr_h);
    if (scr_w == 0 || scr_h == 0)
    {
        scr_w = 1024;
        scr_h = 768;
    }

    //Статус-бар высотой в ячейку (8px - высота дефолтного шрифта)
    bar_h = 8;

    //Регистрация: С этого момента экран принадлежит WM
    if (utty_register() != WM_OK)
    {
        printf("wm: register failed (not logged in?)\n");
        return 1;
    }

    //stdin WM - в raw: События клавиатуры (глобальные хоткеи) читаем сами
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);

    //Таблица глобальных хоткеев: нажатия F2/F3/F5 уходят в ринг tty WM
    uint32_t hotkeys[3] =
    {
        WM_KEY_F2 | (WM_KBD_PRESS << 8),
        WM_KEY_F3 | (WM_KBD_PRESS << 8),
        WM_KEY_F5 | (WM_KBD_PRESS << 8)
    };
    utty_hotkey_set(hotkeys, 3);

    //Первое окно с shell (дискетка - shell=/bin/sekhmet.elf на весь экран,
    //ext2-сборка - WM по boot.cfg: shell=wm, WM сам спавнит Сехмет в окне)
    if (open_window(shell_path) < 0)
    {
        //Оконный режим без окон бессмыслен - откат
        utty_unregister();
        printf("wm: cannot create first window\n");
        return 1;
    }

    composite_all();

    for (;;)
    {
        int layout_changed = 0;

        //1) Глобальные хоткеи (сырые события из ринга tty WM)
        while (u_kbhit())
        {
            uint32_t ev = u_read_scancode();
            if (ev == 0) break;
            uint8_t sc = (uint8_t)(ev & 0xFF);
            uint8_t ty = (uint8_t)((ev >> 8) & 0xFF);
            if (ty != WM_KBD_PRESS) continue;

            if (sc == WM_KEY_F2)
            {
                if (open_window(shell_path) >= 0) layout_changed = 1;
            }
            else if (sc == WM_KEY_F3)
            {
                if (focused >= 0)
                {
                    close_window(focused);
                    layout_changed = 1;
                }
            }
            else if (sc == WM_KEY_F5)
            {
                //Цикл фокуса по используемым окнам
                if (focused >= 0)
                {
                    int next = focused;
                    for (int k = 1; k <= WM_MAX_WINDOWS; k++)
                    {
                        int cand = (focused + k) % WM_MAX_WINDOWS;
                        if (wins[cand].used) { next = cand; break; }
                    }
                    if (next != focused)
                    {
                        focused = next;
                        utty_tty_set_focus(wins[focused].tty_id);
                        layout_changed = 1;
                    }
                }
            }
        }

        //2) Умершие дочерние процессы: shell сам завершился - окно закрывается.
        //   (Сироты-потомки shell на текущем этапе не добиваем - беззаголовочный процесс завершится сам)
        for (int i = 0; i < WM_MAX_WINDOWS; i++)
        {
            if (!wins[i].used) continue;
            if (uproc_wait_poll(wins[i].pid) == 0)
            {
                close_window(i);
                layout_changed = 1;
            }
        }

        //3) Перерисовка: Изменилась версия - забираем прямоугольник
        //   перерисовки со сбросом и переносим регион в прямоугольник окна
        for (int i = 0; i < WM_MAX_WINDOWS; i++)
        {
            if (!wins[i].used) continue;
            wm_win_t *w = &wins[i];
            wm_tty_info_t info;
            if (utty_tty_query(w->tty_id, 1, &info) != WM_OK) continue;
            if (info.dirty_generation == w->last_gen) continue;
            w->last_gen = info.dirty_generation;

            if (info.bbox_rows == 0 || info.bbox_cols == 0) continue;

            //Прямоугольник перерисовки в координатах сетки - клип во вьюпорт окна
            uint32_t r0 = info.bbox_row;
            uint32_t c0 = info.bbox_col;
            uint32_t r1 = info.bbox_row + info.bbox_rows;   //не включено
            uint32_t c1 = info.bbox_col + info.bbox_cols;
            if (r1 > w->view_rows) r1 = w->view_rows;
            if (c1 > w->view_cols) c1 = w->view_cols;
            if (r1 <= r0 || c1 <= c0) continue;   //изменения за пределами вьюпорта

            uint32_t cw = info.cell_w ? info.cell_w : 8;
            uint32_t ch = info.cell_h ? info.cell_h : 8;
            utty_tty_blit(w->tty_id, r0, c0, r1 - r0, c1 - c0,
                          w->x + c0 * cw, w->y + r0 * ch, cfg_color_fill);
            wm_draw_frame(w, i == focused);
        }

        //4) Мигающий курсор focused-окна
        if (focused >= 0 && wins[focused].used)
        {
            wm_tty_info_t info;
            if (utty_tty_query(wins[focused].tty_id, 0, &info) == WM_OK)
            {
                cursor_update(&wins[focused], &info);
            }
        }

        //5) Полная перекладка при изменениях (фон + все окна + статус-бар)
        if (layout_changed)
        {
            composite_all();
        }

        yield();
    }
    return 0;
}
