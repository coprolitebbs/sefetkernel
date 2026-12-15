/*
 * Copyright (C) 2026 SefetOS by Dmitry H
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

//mp_sefet.c — платформенный модуль modplay для SefetOS.
//
//Собирается build.sh вместе с ядром (modplay.c) с -DSEFET_OS;
//здесь системные вызовы ustd (консоль, файлы, сканкоды), аудио через общую
//библиотеку uaudio (AC97/SB16).
//Клавиатура в RAW-режиме:
//Модификаторы не переводятся, Ctrl отслеживаем сами; префикс расширения 0xE0 идет
//отдельным событием, за ним - сканкод стрелки.

#include <stdint.h>

#include "../../../include/ustd.h"
#include "../../../include/umemory.h"
#include "../../../include/uaudio.h"
#include "../../../include/fileattrs.h"

#include "../include/mp_platform.h"

//==========================================================================
//  Консоль
//==========================================================================

void mp_console_write(const char *buf, uint32_t len)
{
    const char *p = buf;
    while (len > 0)
    {
        uint32_t chunk = (len > 4096u) ? 4096u : len;
        u_write(STDOUT, p, chunk);
        p += chunk;
        len -= chunk;
    }
}

void mp_get_geometry(uint32_t *cols, uint32_t *rows)
{
    uint32_t c = 0, r = 0, cw = 8, chh = 8;
    u_get_console_geometry(&c, &r, &cw, &chh);
    if (!c) c = 80;
    if (!r) r = 25;
    *cols = c;
    *rows = r;
}

//==========================================================================
//  Клавиатура: сканкоды -> коды MPK
//
//  Событие: младший байт — сканкод, второй — тип (1 нажатие, 0 отпускание).
//  0xE0 приходит отдельным событием-префиксом. Печатные клавиши мапятся
//  по сканкодам (как и раньше: 0x39 пробел, 0x19 P, 0x26 L...), это
//  независимо от активной раскладки.
//==========================================================================

static uint8_t kbd_ctrl_down;
static uint8_t kbd_extended;

int mp_read_key(void)
{
    for (;;)
    {
        uint32_t ev = u_read_scancode();
        uint32_t sc, type;
        if (!ev) return MPK_NONE;
        sc   = ev & 0xFFu;                    //0xE0 — тоже валидный сканкод
        type = (ev >> 8) & 0xFFu;

        if (sc == 0xE0)                       //префикс расширенных клавиш
        {
            if (type == 1) kbd_extended = 1;
            continue;
        }
        if (sc == 0x1D)                       //Ctrl нажат/отпущен
        {
            kbd_ctrl_down = (type == 1);
            continue;
        }
        if (sc == 0x2A || sc == 0x36) continue;      //Shift — шум
        if (type != 1)                               //отпускания — выплюнуть;
        {                                            //заодно гасим висячий
            kbd_extended = 0;                        //префикс E0 от пары break
            continue;                                //(иначе он съест следующее
        }                                            //обычное нажатие)

        if (kbd_extended)
        {
            kbd_extended = 0;
            switch (sc)
            {
            case 0x48: return MPK_UP;           //стрелка вверх
            case 0x50: return MPK_DOWN;         //стрелка вниз
            case 0x4B: return MPK_LEFT;
            case 0x4D: return MPK_RIGHT;
            }
            continue;
        }

        if (kbd_ctrl_down && sc == 0x2E) return MPK_CTRL_C;   //Ctrl+C

        switch (sc)
        {
        case 0x01: return MPK_ESC;              //ESC
        case 0x1C: return MPK_ENTER;            //Enter
        case 0x10: return 'q';                  //Q
        case 0x19: return 'p';                  //P
        case 0x26: return 'l';                  //L
        case 0x21: return 'f';                  //F — фильтр Amiga
        case 0x0C: return '-';                  //-_ (основной ряд)
        case 0x0D: return '+';                  //=+ (основной ряд)
        case 0x1A: return '[';                  //[
        case 0x1B: return ']';                  //]
        case 0x39: return ' ';                  //пробел
        case 0x4A: return '-';                  //numpad -
        case 0x4E: return '+';                  //numpad +
        }
        //остальное игнорируем
    }
}

void mp_kbd_drain(void)
{
    while (u_read_scancode()) { }
}

//==========================================================================
//  Файлы
//==========================================================================

uint8_t *mp_load_file(const char *path, uint32_t *size)
{
    u_stat_t st;
    int fd;
    uint8_t *buf;
    uint32_t off = 0;

    *size = 0;
    if (stat(path, &st) != 0) return 0;
    if (st.size == 0 || st.size > 4u * 1024 * 1024) return 0;  //MOD > 4 МБ не бывает

    fd = open(path, FS_OPEN_READ);
    if (fd < 0) return 0;

    buf = (uint8_t *)mp_malloc(st.size + 1);
    if (!buf) { close(fd); return 0; }

    while (off < st.size)
    {
        int n = u_read(fd, buf + off, 8192);
        if (n <= 0) break;
        off += (uint32_t)n;
    }
    close(fd);

    if (off < st.size) st.size = off;   //читается меньше, чем stat — живем с этим
    *size = st.size;
    return buf;
}

int mp_is_dir(const char *path)
{
    u_stat_t st;
    if (stat(path, &st) != 0) return -1;
    return (st.attributes & FS_ATTR_DIRECTORY) ? 1 : 0;
}

struct mp_dir
{
    int       fd;
    u_dirent_t ent;
    uint8_t   valid;
};

mp_dir_t *mp_opendir(const char *path)
{
    mp_dir_t *h;
    int fd = open(path, FS_OPEN_READ);
    if (fd < 0) return 0;
    h = (mp_dir_t *)mp_malloc(sizeof(mp_dir_t));
    if (!h) { close(fd); return 0; }
    h->fd = fd;
    h->valid = 0;
    return h;
}

const char *mp_readdir(mp_dir_t *h)
{
    if (!h) return 0;
    if (u_readdir(h->fd, &h->ent) != 0) return 0;
    h->ent.name[sizeof(h->ent.name) - 1] = '\0';
    h->valid = 1;
    return h->ent.name;
}

void mp_closedir(mp_dir_t *h)
{
    if (!h) return;
    close(h->fd);
    mp_free(h);
}

//==========================================================================
//  Аудио (uaudio)
//==========================================================================

static snd_uctl_t *g_ctl;

void mp_audio_set_wav(const char *path) { (void)path; }
void mp_audio_set_fast(void)            { }

int mp_audio_init(void)
{
    return audio_init();
}

int mp_audio_configure(uint32_t rate, mp_audio_fmt_t *out)
{
    //Стерео, при отказе — моно;
    //При отказе в частоте — фактическая частота драйвера (ctl->rate):
    //Кодеки без VRA честно отклоняют чужую частоту
    //(SigmaTel STAC9750/51 на CF-18 фиксирован на 48 кГц, и configure(44100)
    //там отказывает мгновенно, еще до DMA).
    //Модуль рендерится на частоте кодека — вся временная арифметика плеера берется из out->rate
    if (audio_configure(rate, 2, SND_FMT_S16_LE) == 0) out->channels = 2;
    else if (audio_configure(rate, 1, SND_FMT_S16_LE) == 0) out->channels = 1;
    else
    {
        uint32_t fixed = audio_ctl() ? audio_ctl()->rate : 0;
        if (!fixed || fixed == rate) return -1;
        if (audio_configure(fixed, 2, SND_FMT_S16_LE) == 0) out->channels = 2;
        else if (audio_configure(fixed, 1, SND_FMT_S16_LE) == 0) out->channels = 1;
        else return -1;
        rate = fixed;
    }

    g_ctl = audio_ctl();
    out->rate = (g_ctl && g_ctl->rate) ? g_ctl->rate : rate;
    return 0;
}

void mp_audio_start(void) { audio_start(); }

int mp_audio_play(const void *buf, uint32_t bytes)
{
    return audio_play(buf, bytes);
}

uint32_t mp_audio_buf_bytes(void)
{
    //Блокирующая запись в кольцо (audio_play сам ждет места)
    return (g_ctl && g_ctl->buf_bytes) ? g_ctl->buf_bytes : 4096u;
}

void mp_audio_drain(void)  { audio_drain(); }

void mp_audio_finish(void)
{
    audio_drain();
    audio_stop();
    audio_shutdown();
    g_ctl = 0;
}

//==========================================================================
//  Прочее
//==========================================================================

void *mp_malloc(uint32_t n) { return malloc((size_t)n); }
void  mp_free(void *p)      { free(p); }
void  mp_yield(void)        { yield(); }

void mp_platform_init(void)
{
    u_kbd_set_mode(1);     //RAW: читать сканкоды событий
}

void mp_platform_shutdown(void)
{
    mp_kbd_drain();        //автоповтор/отпускания не должны уйти в шелл
    u_kbd_set_mode(0);     //снова COOKED
}
