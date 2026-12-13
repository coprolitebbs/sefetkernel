/*
 * Copyright (C) 2026 SEFETOS by Dmitry H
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

//mp_win.c — платформенный модуль modplay для Windows (mingw64,
//собирается Makefile).
//
//Консоль: включается обработка ANSI (ENABLE_VIRTUAL_TERMINAL_PROCESSING,
//Windows 10+), escape-последовательности ядра идут в stdout как есть.
//
//Клавиатура: _kbhit/_getch; стрелки — через префикс 224, Ctrl+C —
//через GetKeyState (консольный обработчик Ctrl+C отключается).
//
//Аудио: WAV-файл (по умолчанию modplay-out.wav, путь задается -wav),
//в реальном времени; -fast — ускоренный рендер.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <conio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../include/mp_platform.h"

//==========================================================================
//  Консоль
//==========================================================================

static HANDLE g_hout;
static DWORD  g_start_tick;

void mp_console_write(const char *buf, uint32_t len)
{
    DWORD written = 0;
    const char *p = buf;
    while (len > 0)
    {
        DWORD chunk = (len > 32768u) ? 32768u : len;
        if (!WriteFile(g_hout ? g_hout : GetStdHandle(STD_OUTPUT_HANDLE),
                       p, chunk, &written, 0) || written == 0)
            return;
        p += written;
        len -= written;
    }
}

void mp_get_geometry(uint32_t *cols, uint32_t *rows)
{
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    HANDLE h = g_hout ? g_hout : GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(h, &csbi))
    {
        int c = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        int r = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
        if (c < 1) c = 80;
        if (r < 1) r = 25;
        *cols = (uint32_t)c;
        *rows = (uint32_t)r;
    }
    else { *cols = 80; *rows = 25; }
}

//==========================================================================
//  Клавиатура
//==========================================================================

//Состояние разбора: 0 обычный, 1 после префикса 224/0xE0, 2 после ESC
static int  k_state;
static DWORD k_time;

int mp_read_key(void)
{
    for (;;)
    {
        int c;
        if (! _kbhit())
        {
            //одиночный ESC доставляем по таймауту 40 мс
            if (k_state == 2 && (GetTickCount() - k_time) >= 40)
            {
                k_state = 0;
                return MPK_ESC;
            }
            return MPK_NONE;
        }
        c = _getch();
        if (c < 0) return MPK_NONE;

        if (k_state == 1)                       //после 224: коды стрелок
        {
            k_state = 0;
            switch (c)
            {
            case 72: return MPK_UP;
            case 80: return MPK_DOWN;
            case 75: return MPK_LEFT;
            case 77: return MPK_RIGHT;
            }
            continue;
        }
        if (k_state == 2)                       //после ESC
        {
            k_state = 0;
            if (c == 224) { k_state = 1; continue; }
            if (c >= 32 && c < 127) return c;
            continue;
        }

        if (c == 224 || c == 0) { k_state = 1; continue; }
        if (c == 27) { k_state = 2; k_time = GetTickCount(); continue; }

        //Ctrl+C: conio возвращает 'c'/'C', Ctrl отслеживаем сами
        if ((c == 'c' || c == 'C') &&
            (GetKeyState(VK_CONTROL) & 0x8000))
            return MPK_CTRL_C;
        if (c == 3) return MPK_CTRL_C;
        if (c == '\r') return MPK_ENTER;
        if (c >= 32 && c < 127) return c;
        //остальное игнорируем
    }
}

void mp_kbd_drain(void)
{
    while (_kbhit()) (void)_getch();
}

//==========================================================================
//  Файлы
//==========================================================================

uint8_t *mp_load_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    n = ftell(f);
    if (n <= 0 || n > 4L * 1024 * 1024) { fclose(f); return 0; }
    rewind(f);
    buf = (uint8_t *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); return 0; }
    fclose(f);
    *size = (uint32_t)n;
    return buf;
}

int mp_is_dir(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES) return -1;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
}

struct mp_dir
{
    HANDLE               h;
    WIN32_FIND_DATAA     fd;
    uint8_t              first;
};

mp_dir_t *mp_opendir(const char *path)
{
    char pattern[MAX_PATH];
    HANDLE fh;
    mp_dir_t *h;
    size_t n = strlen(path);

    if (n + 3 >= MAX_PATH) return 0;
    memcpy(pattern, path, n);
    if (n && pattern[n - 1] != '/' && pattern[n - 1] != '\\') pattern[n++] = '/';
    pattern[n++] = '*';
    pattern[n] = '\0';

    fh = FindFirstFileA(pattern, &h->fd);
    if (fh == INVALID_HANDLE_VALUE) return 0;
    h = (mp_dir_t *)malloc(sizeof(mp_dir_t));
    if (!h) { FindClose(fh); return 0; }
    h->h = fh;
    h->first = 1;
    return h;
}

const char *mp_readdir(mp_dir_t *h)
{
    if (!h || h->h == INVALID_HANDLE_VALUE) return 0;
    if (!h->first)
    {
        if (!FindNextFileA(h->h, &h->fd)) return 0;
    }
    h->first = 0;
    return h->fd.cFileName;
}

void mp_closedir(mp_dir_t *h)
{
    if (!h) return;
    if (h->h != INVALID_HANDLE_VALUE) FindClose(h->h);
    free(h);
}

//==========================================================================
//  Аудио: WAV-файл в реальном времени
//==========================================================================

static const char *g_wav_path;
static int         g_fast;
static FILE       *g_wav;
static uint32_t    g_wav_rate, g_wav_ch;
static uint64_t    g_wav_bytes;

void mp_audio_set_wav(const char *path) { g_wav_path = path; }
void mp_audio_set_fast(void)            { g_fast = 1; }

int mp_audio_init(void) { return 0; }

int mp_audio_configure(uint32_t rate, mp_audio_fmt_t *out)
{
    uint8_t hdr[44];
    uint32_t br = rate * 4u;

    g_wav_rate = rate;
    g_wav_ch = 2;
    g_wav_bytes = 0;

    g_wav = fopen(g_wav_path ? g_wav_path : "modplay-out.wav", "wb");
    if (!g_wav) return -1;

    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "RIFF", 4);
    memcpy(hdr + 8, "WAVEfmt ", 8);
    hdr[16] = 16;
    hdr[20] = 1;
    hdr[22] = 2;
    memcpy(hdr + 24, &rate, 4);
    memcpy(hdr + 28, &br, 4);
    hdr[32] = 4;
    hdr[34] = 16;
    memcpy(hdr + 36, "data", 4);
    fwrite(hdr, 1, 44, g_wav);

    out->rate = rate;
    out->channels = 2;
    if (!g_fast)
        printf("modplay: writing WAV to %s\n",
               g_wav_path ? g_wav_path : "modplay-out.wav");
    return 0;
}

void mp_audio_start(void) { }

static DWORD tick_ms(void) { return GetTickCount(); }

static int play_wav(const void *buf, uint32_t bytes)
{
    if (!g_fast)
    {
        //реальное время: сколько записано — столько и должно звучать
        DWORD elapsed = tick_ms() - g_start_tick;
        DWORD should = (DWORD)((uint64_t)g_wav_bytes * 1000u /
                               ((uint64_t)g_wav_rate * g_wav_ch * 2u + 1u));
        if (should > elapsed) Sleep(should - elapsed);
    }
    fwrite(buf, 1, bytes, g_wav);
    g_wav_bytes += bytes;
    return 0;
}

int mp_audio_play(const void *buf, uint32_t bytes)
{
    if (!g_wav) return -1;
    return play_wav(buf, bytes);
}

uint32_t mp_audio_buf_bytes(void) { return 4096u; }

void mp_audio_drain(void)
{
    if (g_wav) fflush(g_wav);
}

void mp_audio_finish(void)
{
    if (g_wav)
    {
        uint32_t riff = (uint32_t)(36u + g_wav_bytes);
        uint32_t d = (uint32_t)g_wav_bytes;
        fseek(g_wav, 4, SEEK_SET);
        fwrite(&riff, 4, 1, g_wav);
        fseek(g_wav, 40, SEEK_SET);
        fwrite(&d, 4, 1, g_wav);
        fclose(g_wav);
        g_wav = 0;
        if (g_fast)
            printf("wav written: %s (%llu bytes pcm)\n",
                   g_wav_path ? g_wav_path : "modplay-out.wav",
                   (unsigned long long)g_wav_bytes);
    }
}

//==========================================================================
//  Прочее
//==========================================================================

void *mp_malloc(uint32_t n) { return malloc(n); }
void  mp_free(void *p)      { free(p); }
void  mp_yield(void)        { Sleep(3); }

static BOOL WINAPI ignore_ctrl(DWORD t) { (void)t; return TRUE; }

void mp_platform_init(void)
{
    DWORD mode = 0;
    g_hout = GetStdHandle(STD_OUTPUT_HANDLE);
    //ANSI-обработка (Windows 10+); на старых системах останется как есть
    if (g_hout && g_hout != INVALID_HANDLE_VALUE && GetConsoleMode(g_hout, &mode))
        SetConsoleMode(g_hout, mode | 0x0004u /*ENABLE_VIRTUAL_TERMINAL_PROCESSING*/);
    SetConsoleCtrlHandler(ignore_ctrl, TRUE);   //Ctrl+C как обычная клавиша
    g_start_tick = GetTickCount();
}

void mp_platform_shutdown(void)
{
    SetConsoleCtrlHandler(ignore_ctrl, FALSE);
}
