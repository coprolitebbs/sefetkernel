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

//mp_posix.c — платформенный модуль modplay для POSIX-систем
//(Linux, BSD, macOS; собирается Makefile).
//
//Консоль: raw-режим termios (ISIG выключен — Ctrl+C приходит байтом 0x03),
//ANSI-последовательности пишутся в stdout как есть.
//
//Клавиатура: неблокирующее чтение; ESC-последовательности (стрелки)
//разбираются конечным автоматом с таймаутом 40 мс — одиночный ESC
//доставляется, если продолжение не пришло.
//
//Аудио: OSS /dev/dsp (Linux/BSD) или CoreAudio (macOS, AudioUnit default
//output: рендер-коллбэк тянет S16LE стерео из кольцевого буфера), при
//отказе или явном -wav — WAV-файл. WAV пишется в реальном времени
//(плеер, а не ускоренный рендер); -fast отключает выдерживание темпа.

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <poll.h>
#include <dirent.h>

#if !defined(MP_NO_OSS) && (defined(__linux__) || defined(__FreeBSD__) || \
                            defined(__NetBSD__) || defined(__OpenBSD__) || \
                            defined(__DragonFly__))
#define MP_HAVE_OSS 1
#include <sys/soundcard.h>
#endif

#ifdef __APPLE__
#define MP_HAVE_COREAUDIO 1
#include <AudioUnit/AudioUnit.h>
#include <CoreAudio/CoreAudio.h>

//kAudioObjectPropertyElementMain появился в SDK macOS 12; значение то же,
//что у Master ('mstr'), поэтому на новых SDK используем Main (без
//-Wdeprecated-declarations), а на старых SDK — Master.
#if defined(MAC_OS_VERSION_12_0)
#define MP_AUDIO_ELEMENT kAudioObjectPropertyElementMain
#else
#define MP_AUDIO_ELEMENT kAudioObjectPropertyElementMaster
#endif
#endif

#include "../include/mp_platform.h"

//==========================================================================
//  Консоль
//==========================================================================

static struct termios g_saved_termios;
static int g_termios_saved = 0;

void mp_console_write(const char *buf, uint32_t len)
{
    const char *p = buf;
    while (len > 0)
    {
        ssize_t n = write(1, p, len);
        if (n <= 0) return;
        p += n;
        len -= (uint32_t)n;
    }
}

void mp_get_geometry(uint32_t *cols, uint32_t *rows)
{
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row)
    {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
    }
    else { *cols = 80; *rows = 25; }
}

//==========================================================================
//  Клавиатура
//==========================================================================

static long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

//Состояние разбора ESC-последовательностей:
//0 обычный режим, 1 после ESC, 2 после ESC+'[' или ESC+'O', 3 сбор цифр
static int  k_esc_state;
static long k_esc_time;
static int  k_stdin_eof;               //stdin закрыт (pipe/файл кончился) —
                                       //больше не опрашиваем, иначе busy-spin

static int key_from_csi(unsigned char c)
{
    switch (c)
    {
    case 'A': return MPK_UP;
    case 'B': return MPK_DOWN;
    case 'C': return MPK_RIGHT;
    case 'D': return MPK_LEFT;
    case 'M': return 0;                    //мышь в некоторых терминалах
    }
    if (c >= '0' && c <= '9') { k_esc_state = 3; return -1; }
    return 0;                              //прочие CSI не используем
}

int mp_read_key(void)
{
    unsigned char c;
    ssize_t r;
    if (k_stdin_eof) return MPK_NONE;
    for (;;)
    {
        //poll вместо прямого read: если stdin — pipe без данных (а терминала
        //нет, raw-режим не применился), read бы заблокировал намертво
        struct pollfd pf = { 0, POLLIN, 0 };
        int pr = poll(&pf, 1, (k_esc_state == 1) ? 40 : 0);
        if (pr <= 0)
        {
            //нет данных: зависший одиночный ESC доставляем по таймауту
            if (k_esc_state == 1 && now_ms() - k_esc_time >= 40)
            {
                k_esc_state = 0;
                return MPK_ESC;
            }
            return MPK_NONE;
        }

        r = read(0, &c, 1);
        if (r <= 0)
        {
            if (r == 0) { k_stdin_eof = 1; return MPK_NONE; }  //EOF
            return MPK_NONE;
        }

        if (k_esc_state == 1)
        {
            if (c == 0x1B) { k_esc_time = now_ms(); continue; }   //ESC ESC
            if (c == '[' || c == 'O') { k_esc_state = 2; continue; }
            k_esc_state = 0;
            if (c >= 32 && c < 127) return (int)c;
            if (c == '\r' || c == '\n') return MPK_ENTER;
            continue;
        }
        if (k_esc_state == 2)
        {
            k_esc_state = 0;
            {
                int k = key_from_csi(c);
                if (k != -1) return k;
            }
            continue;
        }
        if (k_esc_state == 3)
        {
            if (c >= '0' && c <= '9') continue;   //хвост "5~", "21~" — игнор
            k_esc_state = 0;
            continue;
        }

        if (c == 0x1B) { k_esc_state = 1; k_esc_time = now_ms(); continue; }
        if (c == 0x03) return MPK_CTRL_C;         //Ctrl+C (ISIG выключен)
        if (c == '\r' || c == '\n') return MPK_ENTER;
        if (c >= 32 && c < 127) return (int)c;
        //остальное игнорируем
    }
}

void mp_kbd_drain(void) { }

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
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return S_ISDIR(st.st_mode) ? 1 : 0;
}

struct mp_dir
{
    DIR *d;
};

mp_dir_t *mp_opendir(const char *path)
{
    DIR *dir = opendir(path);
    mp_dir_t *h;
    if (!dir) return 0;
    h = (mp_dir_t *)malloc(sizeof(mp_dir_t));
    if (!h) { closedir(dir); return 0; }
    h->d = dir;
    return h;
}

const char *mp_readdir(mp_dir_t *h)
{
    struct dirent *e;
    if (!h || !h->d) return 0;
    e = readdir(h->d);
    if (!e) return 0;
    return e->d_name;
}

void mp_closedir(mp_dir_t *h)
{
    if (!h) return;
    if (h->d) closedir(h->d);
    free(h);
}

//==========================================================================
//  Аудио: OSS /dev/dsp или WAV-файл
//==========================================================================

static const char *g_wav_path;         //0 = не задан явно
static int         g_fast;             //быстрый рендер без темпа
static int         g_mode;             //0 нет, 1 OSS, 2 WAV, 3 CoreAudio

#ifdef MP_HAVE_COREAUDIO
//Кольцевой буфер SPSC: продюсер — mp_audio_play() в главном потоке,
//потребитель — рендер-коллбэк CoreAudio в realtime-потоке. Позиции
//монотонно растут, флаги памяти через __atomic (clang/gcc).
#define CA_RING_SIZE (1u << 17)        //128 KiB ~ 0.33 c стерео 48 кГц

static AudioUnit       g_au;                   //default output unit
static uint8_t         g_ca_ring[CA_RING_SIZE];
static volatile uint32_t g_ca_rd, g_ca_wr;     //позиции в байтах
static uint32_t        g_ca_rate, g_ca_ch;

//Рендер-коллбэк: отдаем из кольца ровно формат, заданный в
//kAudioUnitProperty_StreamFormat (S16LE, 2 канала); недолёт — тишина.
static OSStatus ca_render(void *ud, AudioUnitRenderActionFlags *flags,
                          const AudioTimeStamp *ts, UInt32 bus,
                          UInt32 nframes, AudioBufferList *bl)
{
    AudioBuffer *ab = &bl->mBuffers[0];
    uint8_t    *dst = (uint8_t *)ab->mData;
    uint32_t    need = (uint32_t)nframes * g_ca_ch * 2u;
    uint32_t    avail = g_ca_wr - __atomic_load_n(&g_ca_rd, __ATOMIC_ACQUIRE);
    uint32_t    take = (avail < need) ? avail : need;
    uint32_t    pos = (g_ca_rd & (CA_RING_SIZE - 1u));
    (void)ud; (void)flags; (void)ts; (void)bus;
    (void)ab->mNumberChannels;

    if (take)
    {
        uint32_t first = CA_RING_SIZE - pos;
        if (first > take) first = take;
        memcpy(dst, g_ca_ring + pos, first);
        if (take > first) memcpy(dst + first, g_ca_ring, take - first);
        __atomic_store_n(&g_ca_rd, g_ca_rd + take, __ATOMIC_RELEASE);
    }
    if (take < need) memset(dst + take, 0, need - take);
    return noErr;
}

//Открыть default output unit и запустить его в нашем формате.
//0 = успех. Частоту берем номинальную устройства — ядро само подстроит
//частотные таблицы под out->rate (как и с uaudio на SefetOS).
static int ca_configure(uint32_t rate)
{
    AudioComponentDescription cd;
    AudioComponent comp;
    AudioStreamBasicDescription sf;
    AURenderCallbackStruct cb;
    AudioObjectPropertyAddress pa;
    Float64 dev_rate = 0;
    UInt32 sz;
    OSStatus st;

    memset(&cd, 0, sizeof(cd));
    cd.componentType    = kAudioUnitType_Output;
    cd.componentSubType = kAudioUnitSubType_DefaultOutput;
    comp = AudioComponentFindNext(0, &cd);
    if (!comp) return -1;
    if (AudioComponentInstanceNew(comp, &g_au) != noErr) return -1;

    //номинальная частота устройства по умолчанию
    sz = sizeof(AudioDeviceID);
    {
        AudioDeviceID dev = 0;
        if (AudioUnitGetProperty(g_au, kAudioOutputUnitProperty_CurrentDevice,
                                 kAudioUnitScope_Global, 0, &dev, &sz) == noErr &&
            dev)
        {
            pa.mSelector = kAudioDevicePropertyNominalSampleRate;
            pa.mScope    = kAudioObjectPropertyScopeGlobal;
            pa.mElement  = MP_AUDIO_ELEMENT;
            sz = sizeof(dev_rate);
            if (AudioObjectGetPropertyData(dev, &pa, 0, 0, &sz, &dev_rate)
                    == noErr && dev_rate < 8000.0)
                dev_rate = 0;
        }
    }
    if (dev_rate <= 0)
    {
        //запасной путь: формат, который unit сам предлагает на входе
        sz = sizeof(sf);
        if (AudioUnitGetProperty(g_au, kAudioUnitProperty_StreamFormat,
                                 kAudioUnitScope_Input, 0, &sf, &sz) == noErr &&
            sf.mSampleRate >= 8000.0)
            dev_rate = sf.mSampleRate;
    }
    if (dev_rate <= 0)
        dev_rate = rate;         //последний шанс — просить как задумали

    //наш клиентский формат: S16LE стерео; конверсию в формат устройства
    //AUHAL делает сам
    memset(&sf, 0, sizeof(sf));
    sf.mSampleRate       = dev_rate;
    sf.mFormatID         = kAudioFormatLinearPCM;
    sf.mFormatFlags      = kAudioFormatFlagIsSignedInteger |
                           kAudioFormatFlagIsPacked;
    sf.mBytesPerPacket   = 4;
    sf.mFramesPerPacket  = 1;
    sf.mBytesPerFrame    = 4;
    sf.mChannelsPerFrame = 2;
    sf.mBitsPerChannel   = 16;

    st = AudioUnitSetProperty(g_au, kAudioUnitProperty_StreamFormat,
                              kAudioUnitScope_Input, 0, &sf, sizeof(sf));
    if (st == noErr)
    {
        memset(&cb, 0, sizeof(cb));
        cb.inputProc       = ca_render;
        cb.inputProcRefCon = 0;
        st = AudioUnitSetProperty(g_au, kAudioUnitProperty_SetRenderCallback,
                                  kAudioUnitScope_Input, 0, &cb, sizeof(cb));
    }
    if (st == noErr) st = AudioUnitInitialize(g_au);
    if (st == noErr) st = AudioOutputUnitStart(g_au);
    if (st != noErr)
    {
        AudioUnitUninitialize(g_au);
        AudioComponentInstanceDispose(g_au);
        g_au = 0;
        return -1;
    }

    g_ca_rate = (uint32_t)dev_rate;
    g_ca_ch   = 2;
    g_ca_rd = g_ca_wr = 0;
    return 0;
}

//блокирующая запись в кольцо (как write() в OSS)
static int ca_play(const void *buf, uint32_t bytes)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (bytes > 0)
    {
        uint32_t rd   = __atomic_load_n(&g_ca_rd, __ATOMIC_ACQUIRE);
        uint32_t used = g_ca_wr - rd;
        uint32_t free = CA_RING_SIZE - used;
        uint32_t take, pos, first;
        if (free == 0) { usleep(2000); continue; }
        take  = (bytes < free) ? bytes : free;
        pos   = g_ca_wr & (CA_RING_SIZE - 1u);
        first = CA_RING_SIZE - pos;
        if (first > take) first = take;
        memcpy(g_ca_ring + pos, p, first);
        if (take > first) memcpy(g_ca_ring, p + first, take - first);
        __atomic_store_n(&g_ca_wr, g_ca_wr + take, __ATOMIC_RELEASE);
        p     += take;
        bytes -= take;
    }
    return 0;
}
#endif //MP_HAVE_COREAUDIO

#ifdef MP_HAVE_OSS
static int      g_dsp = -1;
static uint32_t g_dsp_rate, g_dsp_ch;
#endif

static FILE     *g_wav;
static uint32_t  g_wav_rate, g_wav_ch;
static uint64_t  g_wav_bytes;
static long      g_wav_t0;

static long now_ms2(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

void mp_audio_set_wav(const char *path) { g_wav_path = path; }
void mp_audio_set_fast(void)            { g_fast = 1; }

int mp_audio_init(void) { return 0; }

int mp_audio_configure(uint32_t rate, mp_audio_fmt_t *out)
{
    g_wav_rate = rate;
    g_wav_ch = 2;
    g_wav_bytes = 0;
    g_wav_t0 = now_ms2();

#ifdef MP_HAVE_OSS
    if (!g_wav_path)
    {
        g_dsp = open("/dev/dsp", O_WRONLY);
        if (g_dsp >= 0)
        {
            int fmt = AFMT_S16_LE, ch = 2, want = (int)rate;
            if (ioctl(g_dsp, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S16_LE)
                { close(g_dsp); g_dsp = -1; }
            else
            {
                if (ioctl(g_dsp, SNDCTL_DSP_CHANNELS, &ch) < 0 || ch < 1) ch = 2;
                if (ioctl(g_dsp, SNDCTL_DSP_SPEED, &want) < 0 || want < 4000) want = (int)rate;
                g_dsp_rate = (uint32_t)want;
                g_dsp_ch = (uint32_t)(ch > 2 ? 2 : ch);
                g_mode = 1;
                out->rate = g_dsp_rate;
                out->channels = g_dsp_ch;
                return 0;
            }
        }
    }
#endif

#ifdef MP_HAVE_COREAUDIO
    if (!g_wav_path && ca_configure(rate) == 0)
    {
        g_mode = 3;
        out->rate = g_ca_rate;
        out->channels = g_ca_ch;
        return 0;
    }
#endif

    //WAV: явно заданный путь или запасной modplay-out.wav
    g_wav = fopen(g_wav_path ? g_wav_path : "modplay-out.wav", "wb");
    if (!g_wav) return -1;
    {
        uint8_t hdr[44];
        uint32_t br = rate * 4u;                    //rate * 2 канала * 2 байта
        memset(hdr, 0, sizeof(hdr));
        memcpy(hdr, "RIFF", 4);
        memcpy(hdr + 8, "WAVEfmt ", 8);
        hdr[16] = 16;                               //fmt chunk size
        hdr[20] = 1;                                //PCM
        hdr[22] = 2;                                //channels
        memcpy(hdr + 24, &rate, 4);
        memcpy(hdr + 28, &br, 4);
        hdr[32] = 4;                                //block align
        hdr[34] = 16;                               //bits
        memcpy(hdr + 36, "data", 4);
        fwrite(hdr, 1, 44, g_wav);
    }
    g_mode = 2;
    out->rate = rate;
    out->channels = 2;
    if (!g_fast)
        printf("modplay: no OSS audio, writing WAV to %s\n",
               g_wav_path ? g_wav_path : "modplay-out.wav");
    return 0;
}

void mp_audio_start(void) { }

static int play_wav(const void *buf, uint32_t bytes)
{
    if (!g_fast)
    {
        //выдерживаем реальное время: сколько должно быть записано к текущей
        //секунде — столько и пишем, иначе убегаем от часов на скорость диска
        long elapsed = now_ms2() - g_wav_t0;
        long should = (long)((uint64_t)g_wav_bytes * 1000u /
                             ((uint64_t)g_wav_rate * g_wav_ch * 2u + 1u));
        if (should > elapsed) usleep((useconds_t)((should - elapsed) * 1000));
    }
    fwrite(buf, 1, bytes, g_wav);
    g_wav_bytes += bytes;
    return 0;
}

int mp_audio_play(const void *buf, uint32_t bytes)
{
#ifdef MP_HAVE_OSS
    if (g_mode == 1)
    {
        const char *p = (const char *)buf;
        while (bytes > 0)
        {
            ssize_t n = write(g_dsp, p, bytes);
            if (n <= 0) return -1;
            p += n;
            bytes -= (uint32_t)n;
        }
        return 0;
    }
#endif
#ifdef MP_HAVE_COREAUDIO
    if (g_mode == 3) return ca_play(buf, bytes);
#endif
    if (g_mode == 2) return play_wav(buf, bytes);
    return -1;
}

uint32_t mp_audio_buf_bytes(void)
{
#ifdef MP_HAVE_OSS
    if (g_mode == 1)
    {
        int b = 0;
        if (ioctl(g_dsp, SNDCTL_DSP_GETBLKSIZE, &b) == 0 && b > 0)
            return (uint32_t)b;
        return 8192u;
    }
#endif
    return 8192u;                    //CoreAudio тоже качаем крупными кусками
}

void mp_audio_drain(void)
{
#ifdef MP_HAVE_OSS
    if (g_mode == 1) { ioctl(g_dsp, SNDCTL_DSP_SYNC, 0); return; }
#endif
#ifdef MP_HAVE_COREAUDIO
    if (g_mode == 3)
    {
        //кольцо доиграть: коллбэк на недолёте выводит тишину
        while (__atomic_load_n(&g_ca_rd, __ATOMIC_ACQUIRE) != g_ca_wr)
            usleep(2000);
        return;
    }
#endif
    if (g_mode == 2 && g_wav) fflush(g_wav);
}

void mp_audio_finish(void)
{
#ifdef MP_HAVE_COREAUDIO
    if (g_mode == 3 && g_au)
    {
        AudioOutputUnitStop(g_au);
        AudioUnitUninitialize(g_au);
        AudioComponentInstanceDispose(g_au);
        g_au = 0;
        g_mode = 0;
        return;
    }
#endif
#ifdef MP_HAVE_OSS
    if (g_mode == 1 && g_dsp >= 0)
    {
        ioctl(g_dsp, SNDCTL_DSP_SYNC, 0);
        close(g_dsp);
        g_dsp = -1;
        g_mode = 0;
        return;
    }
#endif
    if (g_mode == 2 && g_wav)
    {
        uint32_t riff = (uint32_t)(36u + g_wav_bytes);
        fseek(g_wav, 4, SEEK_SET);
        fwrite(&riff, 4, 1, g_wav);
        fseek(g_wav, 40, SEEK_SET);
        {
            uint32_t d = (uint32_t)g_wav_bytes;
            fwrite(&d, 4, 1, g_wav);
        }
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
void  mp_yield(void)        { usleep(3000); }

void mp_platform_init(void)
{
    //raw-режим: без эха, без канонического ввода, без сигналов (Ctrl+C
    //приходит байтом 0x03), без блокировки (VMIN=0/VTIME=0)
    if (tcgetattr(0, &g_saved_termios) == 0)
    {
        g_termios_saved = 1;
        {
            struct termios raw = g_saved_termios;
            raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG | IEXTEN);
            raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL | BRKINT | INPCK);
            //OPOST оставляем: \n в сообщениях переводится в \r\n как обычно
            raw.c_cc[VMIN]  = 0;
            raw.c_cc[VTIME] = 0;
            tcsetattr(0, TCSANOW, &raw);
        }
    }
}

void mp_platform_shutdown(void)
{
    if (g_termios_saved)
    {
        tcsetattr(0, TCSAFLUSH, &g_saved_termios);
        g_termios_saved = 0;
    }
}
