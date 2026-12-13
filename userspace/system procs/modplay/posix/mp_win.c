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
//Windows 10+), escape-последовательности ядра идут в stdout как есть;
//кодовая страница вывода принудительно 65001 (UTF-8) — иначе рамки и
//русские строки в PowerShell превращаются в кракозяблы (как в thoth).
//
//Клавиатура: _kbhit/_getch; стрелки — через префикс 224; Ctrl+C — через
//консольный обработчик (ставит флаг) + байт 0x03 + GetAsyncKeyState как
//резервные пути.
//
//Аудио: waveOut (WinMM, WAVE_MAPPER, очередь из prepared-заголовков —
//блокирующая запись удерживает реальное время); при отказе устройства
//или явном -wav — WAV-файл в реальном времени; -fast — ускоренный рендер.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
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
static UINT   g_saved_cp;              //кодовая страница консоли до нас
static int    g_console_out;           //stdout — реальная консоль
static volatile int g_ctrl_flag;       //Ctrl+C пойман обработчиком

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
        //Ctrl+C мог прийти обработчиком консоли: ENABLE_PROCESSED_INPUT
        //глотает 0x03 из буфера, поэтому байта может не быть вовсе
        if (g_ctrl_flag)
        {
            g_ctrl_flag = 0;
            return MPK_CTRL_C;
        }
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

        //Ctrl+C: conio возвращает 'c'/'C', Ctrl отслеживаем сами;
        //GetAsyncKeyState — реальное состояние, в консоли без цикла
        //сообщений GetKeyState может не обновляться
        if ((c == 'c' || c == 'C') &&
            (GetAsyncKeyState(VK_CONTROL) & 0x8000))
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
    mp_dir_t *h;
    HANDLE fh;
    size_t n = strlen(path);

    if (n + 3 >= MAX_PATH) return 0;
    memcpy(pattern, path, n);
    if (n && pattern[n - 1] != '/' && pattern[n - 1] != '\\') pattern[n++] = '/';
    pattern[n++] = '*';
    pattern[n] = '\0';

    //сначала выделяем структуру: FindFirstFileA пишет данные в &h->fd,
    //писать в неинициализированный указатель нельзя (и это была причина
    //пустого плейлиста: вызов падал с мусорным адресом)
    h = (mp_dir_t *)malloc(sizeof(mp_dir_t));
    if (!h) return 0;
    fh = FindFirstFileA(pattern, &h->fd);
    if (fh == INVALID_HANDLE_VALUE)
    {
        free(h);
        return 0;
    }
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
//  Аудио: waveOut (WinMM) или WAV-файл
//==========================================================================

//waveOut: очередь из prepared-заголовков. mp_audio_play() пишет слот за
//слотом по кругу; когда все заняты — ждет доигрывания ближайшего. Так
//запись сама удерживает реальное время, отдельный поток не нужен.
#define WO_BUFS   6
#define WO_BUFSZ  4096u              //байт на слот (~46 мс стерео 44.1 кГц)

static const char *g_wav_path;       //0 = не задан явно (-wav)
static int         g_fast;           //быстрый рендер без темпа
static int         g_mode;           //0 нет, 1 waveOut, 2 WAV

static HWAVEOUT    g_hwo;
static WAVEHDR     g_hdr[WO_BUFS];
static uint8_t    *g_wo_buf[WO_BUFS];
static uint32_t    g_wo_next;

static FILE       *g_wav;
static uint32_t    g_wav_rate, g_wav_ch;
static uint64_t    g_wav_bytes;

void mp_audio_set_wav(const char *path) { g_wav_path = path; }
void mp_audio_set_fast(void)            { g_fast = 1; }

int mp_audio_init(void) { return 0; }

//Открыть waveOut: S16LE стерео, частоту дает ядро — микшер Windows сам
//ресемплирует под устройство. 0 = успех.
static int wo_configure(uint32_t rate)
{
    WAVEFORMATEX fmt;
    MMRESULT r;
    int i;

    memset(&fmt, 0, sizeof(fmt));
    fmt.wFormatTag      = WAVE_FORMAT_PCM;
    fmt.nChannels       = 2;
    fmt.nSamplesPerSec  = (DWORD)rate;
    fmt.wBitsPerSample  = 16;
    fmt.nBlockAlign     = 4;
    fmt.nAvgBytesPerSec = (DWORD)rate * 4u;
    fmt.cbSize          = 0;

    r = waveOutOpen(&g_hwo, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) return -1;

    for (i = 0; i < WO_BUFS; i++)
    {
        g_wo_buf[i] = (uint8_t *)malloc(WO_BUFSZ);
        if (!g_wo_buf[i])
        {
            while (i-- > 0) { free(g_wo_buf[i]); g_wo_buf[i] = 0; }
            waveOutClose(g_hwo);
            g_hwo = 0;
            return -1;
        }
        memset(&g_hdr[i], 0, sizeof(WAVEHDR));
    }
    g_wo_next = 0;
    return 0;
}

int mp_audio_configure(uint32_t rate, mp_audio_fmt_t *out)
{
    uint8_t hdr[44];
    uint32_t br = rate * 4u;

    g_wav_rate = rate;
    g_wav_ch = 2;
    g_wav_bytes = 0;
    g_start_tick = GetTickCount();

    if (!g_wav_path && wo_configure(rate) == 0)
    {
        g_mode = 1;
        out->rate = rate;
        out->channels = 2;
        return 0;
    }

    //WAV: явно заданный путь (-wav) или отказ waveOut (нет устройства,
    //RDP-сессия без звука и т.п.)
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

    g_mode = 2;
    out->rate = rate;
    out->channels = 2;
    if (!g_fast)
        printf("modplay: no waveOut audio, writing WAV to %s\n",
               g_wav_path ? g_wav_path : "modplay-out.wav");
    return 0;
}

void mp_audio_start(void) { }

static int wo_play(const void *buf, uint32_t bytes)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (bytes > 0)
    {
        WAVEHDR *h = &g_hdr[g_wo_next];
        uint32_t take;
        MMRESULT r;

        if (h->dwFlags & WHDR_PREPARED)
        {
            //слот еще звучит — ждем: именно здесь удерживается реальное время
            while (!(h->dwFlags & WHDR_DONE)) Sleep(2);
            waveOutUnprepareHeader(g_hwo, h, sizeof(WAVEHDR));
            h->dwFlags = 0;
        }

        take = (bytes < WO_BUFSZ) ? bytes : WO_BUFSZ;
        memcpy(g_wo_buf[g_wo_next], p, take);
        memset(h, 0, sizeof(WAVEHDR));
        h->lpData         = (LPSTR)g_wo_buf[g_wo_next];
        h->dwBufferLength = take;
        r = waveOutPrepareHeader(g_hwo, h, sizeof(WAVEHDR));
        if (r == MMSYSERR_NOERROR)
        {
            r = waveOutWrite(g_hwo, h, sizeof(WAVEHDR));
            if (r != MMSYSERR_NOERROR)
            {
                //в очередь не встало: снимаем prepared, слот остается свободен
                waveOutUnprepareHeader(g_hwo, h, sizeof(WAVEHDR));
                h->dwFlags = 0;
            }
        }
        g_wo_next = (g_wo_next + 1) % WO_BUFS;
        p += take;
        bytes -= take;
    }
    return 0;
}

static int play_wav(const void *buf, uint32_t bytes)
{
    if (!g_fast)
    {
        //реальное время: сколько записано — столько и должно звучать
        DWORD elapsed = GetTickCount() - g_start_tick;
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
    if (g_mode == 1) return wo_play(buf, bytes);
    if (g_mode == 2) return play_wav(buf, bytes);
    return -1;
}

uint32_t mp_audio_buf_bytes(void) { return WO_BUFSZ; }

void mp_audio_drain(void)
{
    int i;
    if (g_mode == 1)
    {
        //ждем доигрывания всех поставленных в очередь слотов
        for (i = 0; i < WO_BUFS; i++)
            if (g_hdr[i].dwFlags & WHDR_PREPARED)
                while (!(g_hdr[i].dwFlags & WHDR_DONE)) Sleep(2);
        return;
    }
    if (g_mode == 2 && g_wav) fflush(g_wav);
}

void mp_audio_finish(void)
{
    int i;
    if (g_mode == 1 && g_hwo)
    {
        mp_audio_drain();
        waveOutReset(g_hwo);         //гарантия: всё вне очереди и DONE
        for (i = 0; i < WO_BUFS; i++)
        {
            if (g_hdr[i].dwFlags & WHDR_PREPARED)
                waveOutUnprepareHeader(g_hwo, &g_hdr[i], sizeof(WAVEHDR));
            if (g_wo_buf[i]) { free(g_wo_buf[i]); g_wo_buf[i] = 0; }
        }
        waveOutClose(g_hwo);
        g_hwo = 0;
        g_mode = 0;
        return;
    }
    if (g_mode == 2 && g_wav)
    {
        uint32_t riff = (uint32_t)(36u + g_wav_bytes);
        uint32_t d = (uint32_t)g_wav_bytes;
        fseek(g_wav, 4, SEEK_SET);
        fwrite(&riff, 4, 1, g_wav);
        fseek(g_wav, 40, SEEK_SET);
        fwrite(&d, 4, 1, g_wav);
        fclose(g_wav);
        g_wav = 0;
        g_mode = 0;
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

//Консольный обработчик: не даем системе убить процесс, а ставим флаг —
//его забирает mp_read_key(). Возврат TRUE = событие обработано.
static BOOL WINAPI ctrl_handler(DWORD t)
{
    if (t == CTRL_C_EVENT || t == CTRL_BREAK_EVENT)
    {
        g_ctrl_flag = 1;
        return TRUE;
    }
    return FALSE;
}

void mp_platform_init(void)
{
    DWORD mode = 0;
    g_hout = GetStdHandle(STD_OUTPUT_HANDLE);
    //ANSI-обработка (Windows 10+); на старых системах останется как есть
    if (g_hout && g_hout != INVALID_HANDLE_VALUE && GetConsoleMode(g_hout, &mode))
    {
        g_console_out = 1;
        SetConsoleMode(g_hout, mode | 0x0004u /*ENABLE_VIRTUAL_TERMINAL_PROCESSING*/);
        //UTF-8 на вывод (65001): иначе рамки и русские строки в
        //PowerShell/cmd с системной 866/1251/437 превращаются в кракозяблы
        g_saved_cp = GetConsoleOutputCP();
        SetConsoleOutputCP(65001);
    }
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    g_start_tick = GetTickCount();
}

void mp_platform_shutdown(void)
{
    SetConsoleCtrlHandler(ctrl_handler, FALSE);
    if (g_console_out && g_saved_cp)
        SetConsoleOutputCP(g_saved_cp);       //вернуть кодовую страницу как было
}
