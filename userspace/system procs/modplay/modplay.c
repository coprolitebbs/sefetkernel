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

//modplay — проигрыватель трекерной музыки в формате ProTracker MOD.
//
//Формат: самый распространенный из трекерных (Amiga, 1987+): заголовок
//(название, таблица сэмплов 15 или 31 инструмент по 30 байт, таблица
//ордеров на 128 позиций), 4-байтовые ячейки паттернов (номер сэмпла,
//период ноты, эффект, параметр), данные сэмплов — знаковый 8-битный PCM.
//
//Читает: 15-инструментальные модули (Ultimate SoundTracker, без сигнатуры,
//детект валидностью первого паттерна) и 31-инструментальные по сигнатуре
//("M.K.", "M!K!", "FLT4/8", "NCHN", "NNCH", "NNCN", "OCTA", "CD81", "OKTA",
//"TDZn") — от 1 до 32 каналов.
//
//Эффекты ProTracker: 0 arpeggio, 1/2 portamento up/down, 3/5 tone
//portamento, 4/6 vibrato, 7 tremolo, 8 панорама (PC-расширение), 9 sample
//offset, A volume slide, B order jump, C volume, D pattern break,
//E-семейство (1/2 fine port, 3 glissando, 4/7 формы волны, 5 finetune,
//6 pattern loop, 9 retrigger, A/B fine volume, C cut, D delay, E pattern
//delay), F speed/tempo. Периоды зажимаются в 113..907 (диапазон таблиц
//ProTracker). Циклы сэмпла из одних нулевых байт отключаются: многие
//конвертеры пишут «без цикла» как ll = 1 слово при старте 0, и зацикленные
//нулевые байты глушат канал навсегда (типичный случай — track3.mod).
//
//Микшер: чисто целочисленный (без FPU и 64-битного деления — i386 без
//libgcc), фазовый шаг сэмпла в фиксированной точке Q16:
//  inc = (8363*428)*2^16 / (rate * период)
//финтюн и арпеджио — умножением на зашитые таблицы 2^(f/96) и 2^(k/12)
//(финтюн MOD: 4 бита -8..+7, шаг 1/8 полутона). Период 428 (C-2)
//соответствует традиционным 8363 Гц записи сэмпла. 4 канала — амиговская
//раскладка 0,3 влево / 1,2 вправо; больше 4 — линейное распределение.
//
//Вывод: через общую аудио-библиотеку uaudio (алиас "sound"): стерео
//S16_LE 44.1 кГц (или -rate), при отказе — моно. Кольцо семплов
//пополняется кусками по 256 кадров, старт после двух залитых буферов
//(см. beep.c — прелоад крупнее упирается в usable audio_play).
//
//Клавиатура в RAW-режиме (u_kbd_set_mode(1)), дренаж очереди событий
//независимо от типа (нажатие/отпускание), иначе отпускания забивают
//кольцо драйвера и нажатия начинают теряться. Перед выходом очередь
//дренажится еще раз: автоповтор Esc/Ctrl+C не должен долетать до шелла
//(иначе он вставит управляющий символ в командную строку, консоль
//напечатает его как «←», и следующий CUP промпта попадет на экран буквами).
//
//Визуализация (ASCII-рамка, перерисовка на месте через CUP + EL):
//  — строка состояния: название, order/pattern/row, speed/bpm, время;
//  — VU-столбики по каждому каналу + номер инструмента и нота
//    (классика ProTracker/FT2);
//  — двухстрочный осциллограф мастер-сигнала (как scope в Impulse
//    Tracker/OpenMPT), из кольца моно-суммы;
//  — 8-полосный спектр-анализатор (Winamp-стиль): целочисленный FFT
//    на 128 точек с окном Ханна, AGC и спаданием полос.
//
//Управление: ESC/Q/Ctrl+C — выход, пробел/P — пауза, +/- — громкость,
//L — зацикливание. Опции: modplay [-loop] [-info] [-noviz] [-vol N]
//[-rate N] файл.mod
//
//Хостовый стенд (отладка математики без эмулятора, тот же код микшера):
//  gcc -DMODPLAY_HOST_TEST -O2 "userspace/system procs/modplay/modplay.c"
//      -o /tmp/modplay_host && /tmp/modplay_host test.mod -wav /tmp/out.wav

#ifdef MODPLAY_HOST_TEST
    //-------- хостовый стенд: stdio + WAV вместо uaudio --------
    #include <stdio.h>
    #include <stdlib.h>
    #include <string.h>
    #include <stdint.h>
#else
    #include "../../include/ustd.h"
    #include "../../include/umemory.h"
    #include "../../include/uaudio.h"
#endif

//==========================================================================
//  Таблицы и константы формата
//==========================================================================

//Стандартная таблица периодов ProTracker: C-1..B-3 (36 нот)
#define PT_PERIOD_MIN 113u
#define PT_PERIOD_MAX 907u    //низ таблицы финтюна -8 (856 * 2^(8/96))

static const uint16_t pt_periods[36] =
{
    856, 808, 762, 720, 678, 640, 604, 570, 538, 508, 480, 453,
    428, 404, 382, 360, 340, 320, 302, 285, 269, 254, 240, 226,
    214, 202, 190, 180, 170, 160, 151, 143, 135, 127, 120, 113
};

//Финтюн MOD: 4 бита, -8..+7, шаг 1/8 полутона (коэффициент 2^(f/96)).
//Q16, вычислено заранее: ft_mul[f+8] = round(2^16 * 2^(f/96))
static const uint32_t ft_mul[16] =
{
    61858, 62306, 62757, 63212, 63670, 64132, 64596, 65065,
    65536, 66011, 66489, 66971, 67456, 67945, 68438, 68933
};

//Арпеджио: сдвиг на k полутонов, коэффициент 2^(k/12), Q16
static const uint32_t arp_mul[16] =
{
    65536, 69433, 73562, 77936, 82570, 87480, 92682, 98193,
    104032, 110218, 116772, 123715, 131072, 138866, 147123, 155872
};

//Таблица колебания (вибрато/тремоло): 32 шага, амплитуда 64.
//Вибрато: дельта периода = (таб[pos] * depth) >> 5 (при depth 15 = +/-30,
//совпадает с классикой "таблица +/-255 * depth / 128").
//Тремоло: дельта громкости = (таб[pos] * depth) >> 4.
static const int8_t wave_tab[32] =
{
    0, 12, 24, 36, 45, 53, 59, 63, 64, 63, 59, 53, 45, 36, 24, 12,
    0, -12, -24, -36, -45, -53, -59, -63, -64, -63, -59, -53, -45, -36, -24, -12
};

//База преобразования период -> частота: 8363 Гц * 428 (C-2)
#define C5_BASE (8363u * 428u)

//==========================================================================
//  Служебная математика и мини-строки (i386, без libgcc)
//==========================================================================

//Деление 64/32 алгоритмом сдвигов. Нужно один раз на настройку (base_q16):
//GCC на i386 без libgcc не умеет делить long long аппаратно.
static uint32_t udiv64(uint64_t a, uint32_t b)
{
    uint64_t q = 0;
    uint64_t rem = 0;
    int i;
    if (!b) return 0;
    for (i = 63; i >= 0; i--)
    {
        rem = (rem << 1) | ((a >> i) & 1u);
        if (rem >= (uint64_t)b)
        {
            rem -= (uint64_t)b;
            q |= ((uint64_t)1 << i);
        }
    }
    return (uint32_t)q;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int s_eq(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static void s_zero8(void *dst, uint32_t n)
{
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0;
}

static uint32_t parse_dec(const char *s, int *ok)
{
    uint32_t v = 0;
    *ok = 0;
    if (!s || !*s) return 0;
    for (; *s; s++)
    {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10 + (uint32_t)(*s - '0');
        if (v > 1000000u) return 0;
    }
    *ok = 1;
    return v;
}

//==========================================================================
//  Структуры
//==========================================================================

typedef struct
{
    const uint8_t *data;        //указатель в буфере модуля
    uint32_t       len;         //длина, байт
    uint32_t       loop_start;  //начало цикла, байт от начала
    uint32_t       loop_len;    //длина цикла, байт (0 = без цикла)
    uint8_t        loop_type;   //0 нет, 1 вперед (пинг-понг в MOD не хранится)
    uint8_t        volume;      //0..64
    int8_t         finetune;    //-8..+7
} mod_inst_t;

typedef struct
{
    //голос
    uint8_t        playing;
    const uint8_t *data;
    uint32_t       len, loop_start, loop_len;
    uint8_t        loop_type;
    int8_t         dir;                //направление (задел под пинг-понг)
    int32_t        pos;                //позиция сэмпла, байт
    uint32_t       frac;               //Q16 дробная часть шага
    uint32_t       inc_int, inc_frac;  //шаг за один выходной кадр
    //питч
    int32_t        period;             //текущий период (двигается слайдами)
    int32_t        target_period;      //цель tone portamento (0 = нет)
    uint32_t       porta_speed;        //шаг 3xx (память эффекта)
    uint32_t       port_up, port_down; //шаг 1xx/2xx за тик
    uint8_t        glissando;
    uint8_t        arp_on;
    uint8_t        arp_x, arp_y;
    uint8_t        wave;               //форма волны вибрато/тремоло
    uint32_t       vib_pos, vib_speed, vib_depth;
    uint32_t       tre_pos, tre_speed, tre_depth;
    //громкость
    uint32_t       vol;                //базовая, 0..64
    uint32_t       mixvol;             //с тремоло, 0..64 — то, что едет в микшер
    uint32_t       vol_up, vol_down;   //слайд Axy/5xy/6xy за тик
    uint32_t       panL, panR;         //0..256 (panR = панорама, panL = 256-panR)
    int8_t         inst_ft;            //финтюн активного сэмпла (-8..+7)
    //одноразовое на строку / события
    uint32_t       loop_row, loop_count;   //E6x
    uint32_t       retrig_speed;           //E9x (0 = нет)
    int32_t        cut_tick;               //ECx (-1 = нет)
    int32_t        delay_tick;             //EDx (-1 = нет)
    uint8_t        d_smp;                  //отложенная нота (EDx)
    int32_t        d_period;
} mod_chan_t;

typedef struct
{
    char     title[21];
    uint32_t n_inst;              //15 или 31
    uint32_t n_ch;                //1..32
    uint32_t n_orders;            //1..128
    uint8_t  orders[128];
    uint8_t  restart;
    uint32_t n_patterns;
    const uint8_t *pat_base;      //начало области паттернов
    mod_inst_t inst[31];
} mod_song_t;

//==========================================================================
//  Состояние плеера
//==========================================================================

static mod_song_t song;
static mod_chan_t chan[32];

static uint32_t order, row, tick_in_row;
static uint32_t speed = 6;            //тиков на строку (Fxy, x < 32)
static uint32_t tempo = 125;          //BPM (Fxy, x >= 32): тиков в сек = BPM*2/5
static uint32_t frames_per_tick;
static uint32_t base_q16;             //шаг Q16 периода 1 на данной частоте
static uint32_t tick_acc;             //кадров до следующего тика

static uint8_t  jump_pending; uint8_t jump_to;
static uint8_t  break_pending; uint8_t break_row;
static uint8_t  loop_back_pending; uint8_t loop_row_pending;  //E60
static uint8_t  loop_active;          //петля E6 активна: строка с E6x на витках
                                      //не перечитывается, иначе счетчик сбрасывался
                                      //бы заново и петля не завершалась
static uint32_t row_delay;            //EEx: сколько раз повторить строку
static uint8_t  row_repeat;           //строка повторяется — ноты не трогаем
static uint8_t  song_ended;

static uint32_t out_rate = 44100;     //фактическая частота драйвера
static uint32_t out_ch = 2;
static uint32_t master_q8 = 256;      //общая громкость Q8 (256 = 1.0)
static uint8_t  opt_loop, opt_info, opt_noviz, paused;

static uint32_t cur_smp[32];          //текущий инструмент канала (нота без номера)

static uint32_t viz_mixed_frames;     //смешано кадров всего (для часов визуализации)

//==========================================================================
//  Визуализация: состояние и таблицы
//==========================================================================

#define VIZ_ROWS 8             //высота рамки в строках консоли
#define VIZ_MAXW 78            //максимальная внутренняя ширина
#define VIZ_BUF_N 1024         //кольцо моно-суммы (~23 мс на 44.1 кГц)

static uint8_t  viz_on;                              //рамка активна
static uint32_t viz_cols, viz_rows;                  //геометрия консоли
static uint32_t viz_w;                               //внутренняя ширина рамки
static int32_t  viz_top;                             //верхняя строка рамки
static int16_t  viz_buf[VIZ_BUF_N];                  //кольцо моно-суммы
static uint32_t viz_buf_head;                        //позиция записи в кольце
static uint32_t viz_peak[32];                        //пик канала за интервал
static uint8_t  viz_inst[32];                        //последний инструмент канала
static uint16_t viz_note[32];                        //период последней ноты
static uint32_t viz_band[8];                         //сглаженные полосы спектра
static uint32_t viz_agc;                             //автогейн спектра
static char     viz_out[VIZ_MAXW * 4 * VIZ_ROWS + 256];  //буфер кадра
static uint32_t viz_out_n;                           //заполнение буфера кадра
static uint32_t viz_line_cells;                      //ячеек в текущей строке

//Окно Ханна Q8 для 128 точек: 128 * 0.5 * (1 - cos(pi*i/127))
static const uint8_t viz_win[128] =
{
      0,   0,   0,   0,   0,   0,   1,   1,   1,   2,   2,   2,   3,   3,   4,   4,
      5,   6,   6,   7,   8,   8,   9,  10,  11,  12,  13,  14,  15,  16,  17,  18,
     19,  20,  21,  23,  24,  25,  26,  28,  29,  30,  32,  33,  34,  36,  37,  39,
     40,  42,  43,  45,  46,  48,  49,  51,  52,  54,  55,  57,  58,  60,  62,  63,
     65,  66,  68,  70,  71,  73,  74,  76,  77,  79,  80,  82,  83,  85,  86,  88,
     89,  91,  92,  94,  95,  96,  98,  99, 100, 102, 103, 104, 105, 107, 108, 109,
    110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 120, 121, 122, 122, 123,
    124, 124, 125, 125, 126, 126, 126, 127, 127, 127, 128, 128, 128, 128, 128, 128
};

//Поворачивающие множители e^(-2*pi*i*t/128), Q14 (целочисленный FFT)
static const int16_t viz_cw[64] =
{
    16384,  16364,  16305,  16207,  16069,  15893,  15679,  15426,
    15137,  14811,  14449,  14053,  13623,  13160,  12665,  12140,
    11585,  11003,  10394,   9760,   9102,   8423,   7723,   7005,
     6270,   5520,   4756,   3981,   3196,   2404,   1606,    804,
        0,   -804,  -1606,  -2404,  -3196,  -3981,  -4756,  -5520,
    -6270,  -7005,  -7723,  -8423,  -9102,  -9760, -10394, -11003,
   -11585, -12140, -12665, -13160, -13623, -14053, -14449, -14811,
   -15137, -15426, -15679, -15893, -16069, -16207, -16305, -16364
};

static const int16_t viz_sw[64] =
{
        0,    804,   1606,   2404,   3196,   3981,   4756,   5520,
     6270,   7005,   7723,   8423,   9102,   9760,  10394,  11003,
    11585,  12140,  12665,  13160,  13623,  14053,  14449,  14811,
    15137,  15426,  15679,  15893,  16069,  16207,  16305,  16364,
    16384,  16364,  16305,  16207,  16069,  15893,  15679,  15426,
    15137,  14811,  14449,  14053,  13623,  13160,  12665,  12140,
    11585,  11003,  10394,   9760,   9102,   8423,   7723,   7005,
     6270,   5520,   4756,   3981,   3196,   2404,   1606,    804
};

//==========================================================================
//  Парсер MOD
//==========================================================================

//Сигнатуры 31-инструментальных модулей (4 байта на смещении 1080)
static const char *const mod_sigs[] =
{
    "M.K.", "M!K!", "FLT4", "4CHN", "FLT8", "8CHN", "OCTA", "CD81",
    "OKTA", "16CN", "TDZ1", "TDZ2", "TDZ3", 0
};

//Число каналов по сигнатуре. 0 = не распознано.
static uint32_t sig_channels(const uint8_t *sig)
{
    uint32_t i;
    for (i = 0; mod_sigs[i]; i++)
    {
        if (sig[0] == (uint8_t)mod_sigs[i][0] && sig[1] == (uint8_t)mod_sigs[i][1] &&
            sig[2] == (uint8_t)mod_sigs[i][2] && sig[3] == (uint8_t)mod_sigs[i][3])
        {
            if (sig[0] == 'F' && sig[1] == 'L' && sig[2] == 'T' && sig[3] == '8') return 8;
            if (sig[0] == '8') return 8;                  //8CHN
            if (sig[0] == 'O') return 8;                  //OCTA/OKTA/CD81
            if (sig[0] == '1' && sig[1] == '6') return 16;//16CN
            if (sig[0] == 'T') return sig[3] - '0';       //TDZ1..3
            return 4;                                     //M.K./M!K!/FLT4/4CHN
        }
    }
    if (sig[1] == 'C' && sig[2] == 'H' && sig[3] == 'N' &&
        sig[0] >= '1' && sig[0] <= '9')
        return sig[0] - '0';                              //NCHN: 1..9
    if (sig[2] == 'C' && (sig[3] == 'H' || sig[3] == 'N') &&
        sig[0] >= '0' && sig[0] <= '9' && sig[1] >= '0' && sig[1] <= '9' &&
        !(sig[0] == '0' && sig[1] == '0'))
        return (sig[0] - '0') * 10u + (sig[1] - '0');     //NNCH/NNCN: 10..32
    return 0;
}

//Разбор заголовка одного сэмпла (30 байт), числа Amiga big-endian:
//+22 длина в СЛОВАХ, +24 финтюн, +25 громкость, +26 начало цикла (слова),
//+28 длина цикла (слова). Флага цикла в MOD нет — цикл включен, пока
//длина цикла ненулевая.
static void parse_inst(const uint8_t *rec, mod_inst_t *in)
{
    uint32_t words   = ((uint32_t)rec[22] << 8) | rec[23];
    uint32_t lstart  = ((uint32_t)rec[26] << 8) | rec[27];
    uint32_t llen    = ((uint32_t)rec[28] << 8) | rec[29];
    uint8_t  ft      = rec[24];

    in->len        = words * 2u;
    in->loop_start = lstart * 2u;
    in->loop_len   = llen * 2u;
    in->loop_type  = 0;
    in->volume     = rec[25] > 64 ? 64 : rec[25];
    in->finetune   = (ft & 8) ? (int8_t)(ft & 7) - 8 : (int8_t)(ft & 7);
    in->data       = 0;

    if (in->loop_start + in->loop_len > in->len)
    {
        if (in->loop_start >= in->len) { in->loop_start = 0; in->loop_len = 0; }
        else in->loop_len = in->len - in->loop_start;
    }
    if (in->loop_len < 2) { in->loop_len = 0; }
    if (in->loop_len) in->loop_type = 1;
}

//Проверка "похоже ли это на паттерн": все ячейки валидны
//(период 0 или из таблицы, номер сэмпла в диапазоне)
static int pattern_sane(const uint8_t *cells, uint32_t rows, uint32_t nch,
                        uint32_t max_smp)
{
    uint32_t i;
    for (i = 0; i < rows * nch; i++)
    {
        const uint8_t *c = cells + i * 4;
        uint32_t period = (((uint32_t)c[0] & 0x0Fu) << 8) | c[1];
        uint32_t smp    = ((uint32_t)c[0] & 0xF0u) | (c[2] >> 4);
        if (smp > max_smp) return 0;
        if (period != 0 && (period < PT_PERIOD_MIN || period > 856u)) return 0;
    }
    return 1;
}

//Загрузка модуля из буфера. 0 = успех, -1 = не MOD / битый.
static int mod_load(const uint8_t *buf, uint32_t size, mod_song_t *s)
{
    uint32_t i, pat_off, pat_cells, data_off;
    uint32_t max_pat = 0;
    uint8_t  is31 = 0;

    for (i = 0; i < 20 && i < size; i++)
    {
        s->title[i] = buf[i] ? (char)buf[i] : ' ';
    }
    for (; i < 21; i++) s->title[i] = '\0';
    s->title[20] = '\0';

    //---- 31 или 15 инструментов? ----
    if (size >= 1084)
    {
        uint32_t ch = sig_channels(buf + 1080);
        if (ch != 0)
        {
            s->n_ch = ch;
            is31 = 1;
        }
    }
    if (!is31)
    {
        //Ultimate SoundTracker: 15 сэмплов, паттерны с 600, сигнатуры нет.
        //Эвристика: первый паттерн обязан состоять из валидных ячеек
        if (size < 600u + 64u * 4u * 4u) return -1;
        if (!pattern_sane(buf + 600, 64, 4, 15)) return -1;
        s->n_ch   = 4;
        s->n_inst = 15;
        pat_off   = 600;
    }
    else
    {
        s->n_inst = 31;
        pat_off   = 1084;
    }

    //---- длина песни, рестарт, ордера ----
    if (is31)
    {
        s->n_orders = buf[950];
        s->restart  = buf[951];
        for (i = 0; i < 128; i++) s->orders[i] = buf[952 + i];
    }
    else
    {
        s->n_orders = buf[470];
        s->restart  = buf[471];
        for (i = 0; i < 128; i++) s->orders[i] = buf[472 + i];
    }
    if (s->n_orders == 0 || s->n_orders > 128) s->n_orders = 128;

    //Число паттернов = максимум по ордерам (маркеры FT2 254/255 не считаем)
    for (i = 0; i < s->n_orders; i++)
        if (s->orders[i] < 254u && s->orders[i] + 1u > max_pat)
            max_pat = s->orders[i] + 1u;
    if (max_pat == 0) return -1;
    s->n_patterns = max_pat;

    //---- инструменты ----
    for (i = 0; i < s->n_inst; i++)
        parse_inst(buf + 20 + i * 30, &s->inst[i]);

    //---- геометрия паттернов и сэмплов ----
    pat_cells = 64u * s->n_ch * 4u;
    data_off = pat_off + s->n_patterns * pat_cells;
    if (data_off > size) return -1;          //паттерны не влезли — битый файл
    s->pat_base = buf + pat_off;

    //Сэмплы лежат подряд после паттернов; обрезаем по концу файла
    {
        const uint8_t *p   = buf + data_off;
        const uint8_t *end = buf + size;
        for (i = 0; i < s->n_inst; i++)
        {
            mod_inst_t *in = &s->inst[i];
            uint32_t avail = (uint32_t)(end - p);
            if (in->len > avail) in->len = avail;
            in->data = p;
            if (in->loop_start > in->len) in->loop_start = 0;
            if (in->loop_start + in->loop_len > in->len)
                in->loop_len = (in->len > in->loop_start) ?
                               in->len - in->loop_start : 0;
            if (in->loop_len < 2) { in->loop_len = 0; in->loop_type = 0; }
            //Цикл из одних нулевых байт = «без цикла» в записи многих
            //конвертеров (ll = 1 слово при нулевом старте). Зацикливать
            //тишину бессмысленно — канал молчит, пока ноту не перезапустят;
            //отключаем: сэмпл доигрывает тело как одноразовый и реально
            //слышен (track3.mod: у всех «музыкальных» инструментов цикл
            //00 00, из-за этого модуль играл беззвучно).
            if (in->loop_len && in->data)
            {
                uint32_t k, allz = 1;
                for (k = in->loop_start;
                     k < in->loop_start + in->loop_len; k++)
                {
                    if (in->data[k]) { allz = 0; break; }
                }
                if (allz) { in->loop_len = 0; in->loop_type = 0; }
            }
            p += in->len;
        }
    }
    return 0;
}

//Оценка длительности в секундах: строк * скорость / частота тиков
static uint32_t song_seconds(void)
{
    uint32_t rows = song.n_orders * 64u;
    uint32_t tick_hz = tempo * 2u / 5u;
    if (!tick_hz) tick_hz = 50;
    return rows * speed / tick_hz;
}

static void mod_print_info(void)
{
    uint32_t sec = song_seconds();
    printf("modplay: title \"%s\"\n", song.title);
    printf("modplay: inst %d, channels %d, orders %d, patterns %d\n",
           song.n_inst, song.n_ch, song.n_orders, song.n_patterns);
    printf("modplay: speed %d, tempo %d bpm, length %d min %d sec\n",
           speed, tempo, sec / 60, sec % 60);
}

//==========================================================================
//  Голос: инкремент, громкость, запуск ноты
//==========================================================================

//Значение волны вибрато/тремоло в позиции pos (0 синус, 1 пила, 2 меандр)
static int32_t wave_val(uint32_t pos, uint32_t wave)
{
    uint32_t i = pos & 31u;
    switch (wave & 3u)
    {
        case 1:  return 64 - (int32_t)(i * 4u);  //пила вниз
        case 2:  return (i < 16) ? 64 : -64;     //меандр
        default: return (int32_t)wave_tab[i];    //синус (3 = «случайный» тоже синус)
    }
}

//Пересчет фазового инкремента: период + вибрато, финтюн, арпеджио.
//Вызывается на каждом тике по каждому измененному каналу (одно деление).
static void update_inc(mod_chan_t *c)
{
    int32_t p = c->period;
    uint32_t inc;

    if (!c->playing || p <= 0) return;

    if (c->vib_depth)
        p += (wave_val(c->vib_pos, c->wave) * (int32_t)c->vib_depth) >> 5;
    p = clampi(p, (int32_t)PT_PERIOD_MIN, (int32_t)PT_PERIOD_MAX);

    inc = base_q16 / (uint32_t)p;

    if (c->arp_on)
    {
        uint32_t ph = tick_in_row % 3u;
        uint32_t k = (ph == 1) ? c->arp_x : (ph == 2 ? c->arp_y : 0);
        if (k) inc = (inc * (uint32_t)arp_mul[k]) >> 16;
    }
    if (c->inst_ft)
        inc = (inc * (uint32_t)ft_mul[c->inst_ft + 8]) >> 16;

    c->inc_int  = inc >> 16;
    c->inc_frac = inc & 0xFFFFu;
}

//Рабочая громкость канала: базовая + тремоло, зажата в 0..64
static void update_mixvol(mod_chan_t *c)
{
    int32_t v = (int32_t)c->vol;
    if (c->tre_depth)
        v += (wave_val(c->tre_pos, c->wave) * (int32_t)c->tre_depth) >> 4;
    c->mixvol = (uint32_t)clampi(v, 0, 64);
}

static void chan_set_vol(mod_chan_t *c, uint32_t v)
{
    c->vol = v > 64 ? 64 : v;
    update_mixvol(c);
}

//Подставить данные сэмпла (без перезапуска позиции — для 3xx)
static void set_instrument(mod_chan_t *c, uint32_t smpnum)
{
    mod_inst_t *in;
    if (smpnum == 0 || smpnum > song.n_inst) smpnum = song.n_inst;
    in = &song.inst[smpnum - 1];
    c->data       = in->data;
    c->len        = in->len;
    c->loop_start = in->loop_start;
    c->loop_len   = in->loop_len;
    c->loop_type  = in->loop_type;
    c->inst_ft    = in->finetune;
    chan_set_vol(c, in->volume);
}

//Запуск сэмпла на канале с позиции offset
static void start_sample(mod_chan_t *c, uint32_t smpnum, uint32_t offset)
{
    set_instrument(c, smpnum);
    c->dir = 1;
    c->frac = 0;
    c->pos = (int32_t)offset;
    if (c->len == 0 || offset >= c->len) { c->playing = 0; return; }
    c->playing = 1;
}

//Новая нота (или ре-триггер тем же инструментом). smpnum 0 = остаётся прежний.
static void trigger(mod_chan_t *c, uint32_t smpnum, int32_t period, uint32_t offset)
{
    c->period = period;
    c->target_period = 0;
    c->vib_pos = 0;
    c->tre_pos = 0;
    if (smpnum) start_sample(c, smpnum, offset);
    update_inc(c);
}

//Пристыковать период к таблице (глиссандо): ближайшая нота таблицы
static int32_t snap_period(int32_t p)
{
    uint32_t i, best = 0;
    int32_t bd = 0x7FFFFFF0;
    for (i = 0; i < 36; i++)
    {
        int32_t d = p - (int32_t)pt_periods[i];
        if (d < 0) d = -d;
        if (d < bd) { bd = d; best = i; }
    }
    return (int32_t)pt_periods[best];
}

//==========================================================================
//  Обработка строки и тиков
//==========================================================================

//Указатель на ячейку канала ch строки row текущего паттерна
static const uint8_t *cell_ptr(uint32_t ch)
{
    uint32_t pat = song.orders[order];
    if (pat >= song.n_patterns) pat = song.n_patterns - 1;
    return song.pat_base + pat * (64u * song.n_ch * 4u)
         + (row * song.n_ch + ch) * 4u;
}

//Команды + ноты одной ячейки (тик 0 каждой строки).
//Громкостные команды (C, EA, EB) применяются ПОСЛЕ триггера ноты:
//иначе сэмпл, запущенный той же ячейкой, затер бы их своей громкостью.
static void process_cell(uint32_t ch)
{
    const uint8_t *cc = cell_ptr(ch);
    mod_chan_t *c = &chan[ch];
//Раскладка байта 2 ячейки MOD: старший нибл — младшие 4 бита номера
//сэмпла, младший нибл — номер эффекта (0..15). Раньше ниблы были
//перепутаны местами, и все реальные модули (эффект Cxx и т.п.)
//превращались в «триггер пустого сэмпла»: первые такты играют,
//дальше тишина при живом движке.
    uint32_t smp    = ((uint32_t)cc[0] & 0xF0u) | (cc[2] >> 4);
    uint32_t period = (((uint32_t)cc[0] & 0x0Fu) << 8) | cc[1];
    uint32_t cmd    = (uint32_t)(cc[2] & 0x0Fu);
    uint32_t par    = cc[3];
    uint32_t hi = par >> 4, lo = par & 0x0Fu;
    uint32_t offset = 0;
    int32_t  pending_vol = -1;
    int32_t  pending_fine = 0;

    //сброс одноразового на строку
    c->cut_tick = -1;
    c->delay_tick = -1;

    switch (cmd)
    {
        case 0x0:  //arpeggio
            if (par) { c->arp_on = 1; c->arp_x = (uint8_t)hi; c->arp_y = (uint8_t)lo; }
            else     { c->arp_on = 0; }
            break;
        case 0x1:  //portamento up: период уменьшается (питч растет)
            if (par) { c->port_up = par; c->port_down = 0; }
            else     { c->port_up = 0; c->port_down = 0; }   //100 — стоп слайда (FT2)
            break;
        case 0x2:  //portamento down
            if (par) { c->port_up = 0; c->port_down = par; }
            else     { c->port_up = 0; c->port_down = 0; }
            break;
        case 0x3:  //tone portamento
            if (par) c->porta_speed = par;
            if (period)
                c->target_period = c->glissando ?
                    snap_period((int32_t)period) : (int32_t)period;
            break;
        case 0x4:  //vibrato
            if (par) { c->vib_depth = hi; c->vib_speed = lo; }
            break;
        case 0x5:  //tone portamento + volume slide
            if (hi)      { c->vol_up = hi; c->vol_down = 0; }
            else if (lo) { c->vol_up = 0; c->vol_down = lo; }
            if (period)
                c->target_period = c->glissando ?
                    snap_period((int32_t)period) : (int32_t)period;
            break;
        case 0x6:  //vibrato + volume slide
            if (hi)      { c->vol_up = hi; c->vol_down = 0; }
            else if (lo) { c->vol_up = 0; c->vol_down = lo; }
            break;
        case 0x7:  //tremolo
            if (par) { c->tre_depth = hi; c->tre_speed = lo; }
            break;
        case 0x8:  //панорама 8xx (PC-расширение классического MOD)
            c->panR = (par * 256u) / 255u;
            c->panL = 256u - c->panR;
            break;
        case 0x9:  //sample offset
            offset = par << 8;
            if (!period && c->playing) c->pos = (int32_t)offset;
            break;
        case 0xA:  //volume slide
            if (hi)      { c->vol_up = hi; c->vol_down = 0; }
            else if (lo) { c->vol_up = 0; c->vol_down = lo; }
            else         { c->vol_up = 0; c->vol_down = 0; }  //A00 — стоп слайда (FT2)
            break;
        case 0xB:  //order jump (первый B/D строки выигрывает)
            if (!jump_pending && !break_pending)
            {
                jump_pending = 1;
                jump_to = par;
            }
            break;
        case 0xC:  //set volume (после триггера ноты)
            pending_vol = (int32_t)par;
            break;
        case 0xD:  //pattern break (параметр — BCD)
            if (!jump_pending && !break_pending)
            {
                break_pending = 1;
                break_row = hi * 10u + lo;
                if (break_row > 63) break_row = 0;
            }
            break;
        case 0xE:  //E-семейство
            switch (hi)
            {
                case 0x1:  //fine portamento up (мгновенно, раз в строку)
                    c->period = clampi(c->period - (int32_t)lo,
                                       (int32_t)PT_PERIOD_MIN, (int32_t)PT_PERIOD_MAX);
                    update_inc(c);
                    break;
                case 0x2:  //fine portamento down
                    c->period = clampi(c->period + (int32_t)lo,
                                       (int32_t)PT_PERIOD_MIN, (int32_t)PT_PERIOD_MAX);
                    update_inc(c);
                    break;
                case 0x3:  //glissando on/off
                    c->glissando = lo ? 1 : 0;
                    break;
                case 0x4:  //форма волны вибрато
                    c->wave = (uint8_t)(lo & 3u);
                    break;
                case 0x5:  //finetune текущего сэмпла
                {
                    uint8_t f = (uint8_t)lo;
                    c->inst_ft = (f & 8) ? (int8_t)(f & 7) - 8 : (int8_t)f;
                    update_inc(c);
                    break;
                }
                case 0x6:  //pattern loop
                    if (lo)
                    {
                        //маркер начала и счетчик: только если петля не активна —
                        //строка E6x исполняется заново на каждом витке, и без
                        //этой оговорки счетчик сбрасывался бы вечно
                        if (!loop_active) { c->loop_count = lo; c->loop_row = row; }
                    }
                    else if (c->loop_count)
                    {
                        c->loop_count--;
                        if (c->loop_count)
                        {
                            loop_active = 1;
                            loop_back_pending = 1;
                            loop_row_pending = (uint8_t)c->loop_row;
                        }
                        else loop_active = 0;
                    }
                    break;
                case 0x7:  //форма волны тремоло
                    c->wave = (uint8_t)(lo & 3u);
                    break;
                case 0x9:  //retrigger ноты каждые lo тиков (0 = выкл)
                    c->retrig_speed = lo;
                    break;
                case 0xA:  //fine volume slide up (после триггера)
                    pending_fine = (int32_t)lo;
                    break;
                case 0xB:  //fine volume slide down (после триггера)
                    pending_fine = -(int32_t)lo;
                    break;
                case 0xC:  //cut note на тике lo
                    if (lo == 0) { pending_vol = 0; c->cut_tick = -1; }
                    else c->cut_tick = (int32_t)lo;
                    break;
                case 0xD:  //delay note на lo тиков
                    if (lo)
                    {
                        c->delay_tick = (int32_t)lo;
                        c->d_smp = (uint8_t)smp;
                        c->d_period = (int32_t)period;
                        smp = 0;           //нота уедет на тик lo
                        period = 0;
                    }
                    break;
                case 0xE:  //pattern delay: повторить строку lo раз
                    if (lo) row_delay = lo;
                    break;
                default:   //0x0 filter, 0x8, 0xF — игнорируем
                    break;
            }
            break;
        case 0xF:  //speed / tempo
            if (par >= 32) tempo = par;
            else if (par >= 1) speed = par;
            if (par >= 32)
            {
                frames_per_tick = (out_rate * 5u + tempo) / (tempo * 2u);
                if (!frames_per_tick) frames_per_tick = 1;
            }
            break;
        default:
            break;
    }

    //---- ноты ----
    if (cmd == 0x3 || cmd == 0x5)
    {
        //tone portamento: инструмент меняется без перезапуска сэмпла
        if (smp > song.n_inst) smp = song.n_inst;
        if (smp)
        {
            cur_smp[ch] = smp;
            if (c->playing) set_instrument(c, smp);
        }
    }
    else
    {
        if (smp > song.n_inst) smp = song.n_inst;
        if (smp) cur_smp[ch] = smp;

        if (smp)
        {
            if (period) trigger(c, smp, (int32_t)period, offset);
            else
            {
                //сэмпл без ноты: ре-триггер (поведение mikmod/libmodplug)
                if (c->period) trigger(c, smp, c->period, offset);
            }
        }
        else if (period)
        {
            //нота без сэмпла: последний инструмент канала
            trigger(c, cur_smp[ch], (int32_t)period, offset);
        }
    }

    //визуализация: последний инструмент и нота канала (как в шапке FT2)
    if (viz_on)
    {
        viz_inst[ch] = (uint8_t)cur_smp[ch];
        if (period) viz_note[ch] = (uint16_t)period;
    }

    //---- отложенные громкостные команды ----
    if (pending_vol >= 0)
    {
        //C00 и EC0 — просто громкость 0 (PT не убивает голос, сэмпл
        //продолжает крутиться в тишине; новый триггер вернет громкость)
        chan_set_vol(c, (uint32_t)pending_vol);
    }
    else if (pending_fine)
    {
        int32_t v = (int32_t)c->vol + pending_fine;
        chan_set_vol(c, (uint32_t)clampi(v, 0, 64));
    }

    update_inc(c);
    update_mixvol(c);
}

//Продолжающиеся эффекты (тики 1..speed-1)
static void apply_tick(uint32_t ch)
{
    mod_chan_t *c = &chan[ch];

    //отложенная нота (EDx)
    if (c->delay_tick == (int32_t)tick_in_row)
    {
        c->delay_tick = -1;
        trigger(c, c->d_smp, c->d_period, 0);
        update_mixvol(c);
        return;
    }

    //cut (ECx)
    if (c->cut_tick == (int32_t)tick_in_row)
    {
        chan_set_vol(c, 0);
        c->cut_tick = -1;
    }

    //retrigger (E9x)
    if (c->retrig_speed && tick_in_row &&
        tick_in_row % c->retrig_speed == 0)
    {
        if (c->playing && c->len) { c->pos = 0; c->frac = 0; c->dir = 1; }
    }

    //portamento up/down (1xx/2xx)
    if (c->port_up)
    {
        c->period = clampi(c->period - (int32_t)c->port_up,
                           (int32_t)PT_PERIOD_MIN, (int32_t)PT_PERIOD_MAX);
        update_inc(c);
    }
    else if (c->port_down)
    {
        c->period = clampi(c->period + (int32_t)c->port_down,
                           (int32_t)PT_PERIOD_MIN, (int32_t)PT_PERIOD_MAX);
        update_inc(c);
    }

    //tone portamento (3xx/5xx): движение к цели со скоростью porta_speed
    if (c->target_period && c->porta_speed)
    {
        int32_t step = (int32_t)c->porta_speed;
        int32_t diff = c->target_period - c->period;
        if (diff > 0)
            c->period = (step >= diff) ? c->target_period : c->period + step;
        else if (diff < 0)
            c->period = (-step <= diff) ? c->target_period : c->period - step;
        update_inc(c);
    }

    //arpeggio: инкремент пересчитывается каждый тик (фаза tick_in_row % 3)
    if (c->arp_on) update_inc(c);

    //vibrato: волна еддет каждый тик
    if (c->vib_depth)
    {
        c->vib_pos += c->vib_speed;
        update_inc(c);
    }

    //volume slide (Axy/5xy/6xy)
    if (c->vol_up || c->vol_down)
    {
        int32_t v = (int32_t)c->vol + (int32_t)c->vol_up - (int32_t)c->vol_down;
        chan_set_vol(c, (uint32_t)clampi(v, 0, 64));
    }

    //tremolo: волна громкости
    if (c->tre_depth)
    {
        c->tre_pos += c->tre_speed;
        update_mixvol(c);
    }
}

//Переход на следующую строку/ордер
static void advance_row(void)
{
    if (row_delay)
    {
        row_delay--;
        row_repeat = 1;      //строка повторится: ноты и команды не трогаем
        return;
    }
    row_repeat = 0;

    uint32_t nrow = row + 1;
    uint32_t nord = order;

    if (jump_pending)          //Bxx: на ордер jump_to, строка 0
    {
        nord = jump_to;
        nrow = 0;
    }
    else if (break_pending)    //Dxx: следующий ордер, строка break_row
    {
        nord = order + 1;
        nrow = break_row;
    }
    else if (loop_back_pending)  //E60: назад на loop_row того же ордера
    {
        nrow = loop_row_pending;
    }
    jump_pending = break_pending = 0;
    loop_back_pending = 0;

    if (nrow >= 64) { nrow = 0; nord++; }

    if (nord >= song.n_orders)
    {
        if (!opt_loop) { song_ended = 1; return; }
        nord = (song.restart < song.n_orders) ? song.restart : 0;
    }

    row = nrow;
    order = nord;
}

//Один тик движка: тик 0 — разбор ячеек строки, дальше — эффекты
static void mod_tick(void)
{
    uint32_t ch;

    if (tick_in_row == 0)
    {
        if (!row_repeat)
            for (ch = 0; ch < song.n_ch; ch++) process_cell(ch);
        else
            row_repeat = 0;
    }
    else
    {
        for (ch = 0; ch < song.n_ch; ch++) apply_tick(ch);
    }

    tick_in_row++;
    if (tick_in_row >= speed)
    {
        tick_in_row = 0;
        advance_row();
    }
}

//==========================================================================
//  Микшер
//==========================================================================

//Генерация frames кадров в out (чередование out_ch каналов S16_LE)
static uint32_t mix_frames(int16_t *out, uint32_t frames)
{
    uint32_t f, ch;
    for (f = 0; f < frames; f++)
    {
        int32_t accL = 0, accR = 0;

        if (!song_ended)
        {
            if (tick_acc > 0) tick_acc--;
            if (tick_acc == 0)
            {
                mod_tick();
                tick_acc = frames_per_tick;
            }
        }

        for (ch = 0; ch < song.n_ch; ch++)
        {
            mod_chan_t *c = &chan[ch];
            int32_t s, cv;
            uint32_t fr;
            if (!c->playing || !c->data || !c->mixvol) continue;

            s  = (int8_t)c->data[c->pos];
            cv = s * (int32_t)c->mixvol;
            accL += (cv * (int32_t)c->panL) >> 8;
            accR += (cv * (int32_t)c->panR) >> 8;

            //визуализация: пик канала за интервал (|s| * громкость <= 8192);
            //шкала 4096: типичный уровень |s|*vol ~ 1500..3000 -> 15..30 из 40
            if (viz_on)
            {
                int32_t a = (s < 0 ? -s : s) * (int32_t)c->mixvol;
                if (a > viz_peak[ch]) viz_peak[ch] = a;
            }

            //шаг позиции
            fr = c->frac + c->inc_frac;
            c->pos += (int32_t)c->inc_int + (int32_t)(fr >> 16);
            c->frac = fr & 0xFFFFu;

            //циклы
            if (c->loop_len)
            {
                int32_t ls = (int32_t)c->loop_start;
                int32_t le = (int32_t)(c->loop_start + c->loop_len);
                if (c->loop_type == 2)
                {
                    if (c->dir > 0 && c->pos >= le) { c->pos = le - 1; c->dir = -1; }
                    else if (c->dir < 0 && c->pos <= ls) { c->pos = ls; c->dir = 1; }
                }
                else if (c->pos >= le)
                    c->pos = ls + ((c->pos - ls) % (int32_t)c->loop_len);
            }
            else if (c->pos >= (int32_t)c->len)
                c->playing = 0;
        }

        //визуализация: моно-сумма в кольцо (осциллограф + спектр)
        //>>6: полный канал дает ~±128, типичная музыка 20..60 — удобно
        //для фиксированного порога осциллографа
        if (viz_on)
        {
            int32_t mv = (accL + accR) >> 6;
            if (mv > 32767) mv = 32767;
            else if (mv < -32768) mv = -32768;
            viz_buf[viz_buf_head & (VIZ_BUF_N - 1u)] = (int16_t)mv;
            viz_buf_head++;
        }

        //вывод: мастер-громкость и зажим S16
        if (out_ch == 2)
        {
            int32_t L = (accL * (int32_t)master_q8) >> 8;
            int32_t R = (accR * (int32_t)master_q8) >> 8;
            out[0] = (int16_t)clampi(L, -32768, 32767);
            out[1] = (int16_t)clampi(R, -32768, 32767);
            out += 2;
        }
        else
        {
            int32_t M = ((accL + accR) * (int32_t)master_q8) >> 8;
            out[0] = (int16_t)clampi(M, -32768, 32767);
            out += 1;
        }
    }
    return frames;
}

//==========================================================================
//  Визуализация: вывод кадра
//==========================================================================

#ifndef MODPLAY_HOST_TEST
static void viz_write(const char *buf, uint32_t n)
{
    u_write(STDOUT, buf, n);
}
#else
static void viz_write(const char *buf, uint32_t n)
{
    fwrite(buf, 1, n, stdout);
}
#endif

//UTF-8 кодпойнт в буфер кадра (возвращает число байт)
static int utf8_put(char *out, uint32_t cp)
{
    if (cp < 0x80)   { out[0] = (char)cp; return 1; }
    if (cp < 0x800)  { out[0] = (char)(0xC0 | (cp >> 6));
                       out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

static void vo_out_reset(void)
{
    viz_out_n = 0;
}

static void vo_cp(uint32_t cp)
{
    if (viz_out_n < sizeof(viz_out) - 8)
        viz_out_n += (uint32_t)utf8_put(viz_out + viz_out_n, cp);
    viz_line_cells++;
}

//Шестнадцатеричное число с ведущими нулями (номер инструмента "0F")
static void vo_u_hex(uint32_t v, uint32_t width)
{
    char tmp[8];
    int t = 0;
    if (!v) tmp[t++] = '0';
    while (v && t < 8)
    {
        uint32_t d = v & 15u;
        tmp[t++] = (char)(d < 10u ? '0' + d : 'A' + d - 10u);
        v >>= 4;
    }
    while ((uint32_t)t < width) { vo_cp('0'); width--; }
    while (t > 0) vo_cp((uint32_t)tmp[--t]);
}

//Строка UTF-8: байты копируются как есть, ячейки считаются по кодпойнтам
static void vo_s(const char *s)
{
    while (*s)
    {
        uint8_t c = (uint8_t)*s;
        uint32_t cp, acc;
        int n, k;
        if (c < 0x80)              { cp = c; n = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; n = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; n = 3; }
        else { s++; continue; }    //битый байт — пропускаем
        acc = cp;
        for (k = 1; k < n && (uint8_t)s[k]; k++)
            acc = (acc << 6) | ((uint8_t)s[k] & 0x3Fu);
        if (viz_out_n + (uint32_t)k >= sizeof(viz_out) - 8) return;
        for (n = 0; n < k; n++) viz_out[viz_out_n++] = s[n];
        viz_line_cells++;
        s += k;
    }
}

//Десятичное число с выравниванием вправо на width ячеек
static void vo_u(uint32_t v, uint32_t width)
{
    char tmp[12];
    int t = 0;
    if (!v) tmp[t++] = '0';
    while (v && t < 12) { tmp[t++] = (char)('0' + (v % 10u)); v /= 10u; }
    while ((uint32_t)t < width) { vo_cp(' '); width--; }
    while (t > 0) vo_cp((uint32_t)tmp[--t]);
}

//CUP, 1-based координаты (1;1 — левый верхний угол)
static void vo_cup(int32_t row1, int32_t col1)
{
    if (viz_out_n >= sizeof(viz_out) - 24) return;
    viz_out[viz_out_n++] = 0x1B;
    viz_out[viz_out_n++] = '[';
    viz_line_cells = 0;
    vo_u((uint32_t)row1, 0);
    viz_out[viz_out_n++] = ';';
    vo_u((uint32_t)col1, 0);
    viz_out[viz_out_n++] = 'H';
}

//Цвет: "32m" зеленый, "33m" желтый, "31m" красный, "36m" циан, "0m" сброс
static void vo_color(const char *code)
{
    if (viz_out_n >= sizeof(viz_out) - 12) return;
    viz_out[viz_out_n++] = 0x1B;
    viz_out[viz_out_n++] = '[';
    while (*code) viz_out[viz_out_n++] = *code++;
}

//Дополнить текущую строку пробелами до ширины рамки
static void vo_padline(void)
{
    while (viz_line_cells < viz_w) vo_cp(' ');
}

//Полоса уровня 0..cells*4: ' ' / ░ / ▒ / ▓ / █
static void vo_bar(uint32_t level, uint32_t cells)
{
    static const uint32_t sub[4] = { ' ', 0x2591, 0x2592, 0x2593 };
    uint32_t i, full = level >> 2, rem = level & 3u;
    for (i = 0; i < cells; i++)
    {
        if (i < full)          vo_cp(0x2588);   //█
        else if (i == full && rem) vo_cp(sub[rem]);
        else                   vo_cp(' ');
    }
}

//Название ноты по периоду: ближайший к таблице ProTracker ("C-3", "F#2"...)
static const char *const viz_nn[12] =
{
    "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"
};

static void vo_note(uint32_t period)
{
    uint32_t i, best = 0;
    int32_t bd = 0x7FFFFFF0;
    for (i = 0; i < 36; i++)
    {
        int32_t d = (int32_t)period - (int32_t)pt_periods[i];
        if (d < 0) d = -d;
        if (d < bd) { bd = d; best = i; }
    }
    vo_s(viz_nn[best % 12u]);
    vo_cp((uint32_t)('1' + best / 12u));
}

//Целочисленный FFT на 128 точек (radix-2, Q14) -> 8 полос спектра
static void viz_spectrum(void)
{
    int32_t re[128], im[128];
    uint32_t e[8];
    uint32_t i, k, len, maxe = 1;
    static const uint16_t bedge[9] = { 1, 3, 5, 8, 13, 19, 27, 39, 64 };

    //децимация кольца: 128 точек с шагом 8 кадров (окно 1024 кадра).
    //>>9 а не >>8: mv доходит до ±1024, и без лишнего сдвига суммы FFT
    //превышают ±65536 — квадрат переполнял int32 и полосы липли к максимуму
    for (i = 0; i < 128; i++)
    {
        uint32_t idx = (viz_buf_head + (i << 3) - VIZ_BUF_N) & (VIZ_BUF_N - 1u);
        re[i] = ((int32_t)viz_buf[idx] * (int32_t)viz_win[i]) >> 9;
        im[i] = 0;
    }
    //битреверс (7 бит)
    for (i = 0; i < 128; i++)
    {
        uint32_t r = 0, b = i;
        for (k = 0; k < 7; k++) { r = (r << 1) | (b & 1u); b >>= 1; }
        if (i < r)
        {
            int32_t t = re[i]; re[i] = re[r]; re[r] = t;
            t = im[i]; im[i] = im[r]; im[r] = t;
        }
    }
    //бабочки
    for (len = 2; len <= 128u; len <<= 1)
    {
        uint32_t half = len >> 1, step = 128u / len;
        for (i = 0; i < 128; i += len)
        {
            for (k = 0; k < half; k++)
            {
                uint32_t t = k * step;
                int32_t c = viz_cw[t], s = viz_sw[t];
                int32_t ur = re[i + k], ui = im[i + k];
                int32_t vr = re[i + k + half], vi = im[i + k + half];
                int32_t tr = (vr * c + vi * s) >> 14;
                int32_t ti = (vi * c - vr * s) >> 14;
                re[i + k] = ur + tr;  im[i + k] = ui + ti;
                re[i + k + half] = ur - tr;  im[i + k + half] = ui - ti;
            }
        }
    }
    //энергия полос: средняя |X|^2 по бинам полосы (DC не считаем);
    //среднее отличает полосы лучше максимума — на барабанных модулях
    //максимум держит все полосы в насыщении
    for (k = 0; k < 8; k++)
    {
        uint32_t m = 0, n = bedge[k + 1] - bedge[k];
        for (i = bedge[k]; i < bedge[k + 1]; i++)
        {
            int32_t a = re[i], b2 = im[i];
            uint32_t p = (uint32_t)((a * a) >> 1) + (uint32_t)((b2 * b2) >> 1);
            m += p / n;
        }
        e[k] = m;
        if (m > maxe) maxe = m;
    }
    //AGC: медленно спадающий максимум энергии (без деления на ноль)
    if (maxe > viz_agc) viz_agc = maxe;
    else if (viz_agc > 16) viz_agc -= viz_agc >> 4;
    //уровни полос 0..24: квадратный корень от относительной энергии —
    //без него тихие полосы почти не видны на фоне громких
    for (k = 0; k < 8; k++)
    {
        //e[k]*576 переполняет uint32 (энергия до ~5e8) — делим через udiv64
        uint32_t rel = udiv64((uint64_t)e[k] * 576u, viz_agc);  //0..576
        uint32_t lvl = 0;
        while (lvl < 24u && (lvl + 1u) * (lvl + 1u) <= rel) lvl++;
        //инерционное спадание; вычитание только если есть что вычитать —
        //иначе 0-2 уходит в uint32-максимум и полоса навсегда липнет к
        //потолку (после тихих окон весь спектр стоял на максимуме)
        if (lvl < viz_band[k])
            lvl = (viz_band[k] >= 2u) ? viz_band[k] - 2u : 0u;
        viz_band[k] = lvl;
    }
}

//Кадр: 8 строк рамки, каждая — CUP + EL + содержимое
static void draw_viz(void)
{
    uint32_t ch, i;
    uint32_t pat = song.orders[order];
    if (pat >= song.n_patterns) pat = song.n_patterns - 1;
    uint32_t sec = viz_mixed_frames / out_rate;

    viz_spectrum();
    vo_out_reset();

    //строка 0: шапка
    vo_cup(viz_top + 1, 1);
    vo_color("32m");
    vo_cp(0x2554); vo_cp(0x2550);                    //╔═
    vo_s("[ modplay ]");
    for (i = 0; i < viz_w - 11u; i++) vo_cp(0x2550); //═
    vo_color("0m"); vo_cp(0x2557);                   //╗

    //строка 1: состояние
    vo_cup(viz_top + 2, 1);
    vo_color("32m"); vo_cp(0x2551);
    {
        char t[21];
        for (i = 0; i < 20; i++)
        {
            char c = song.title[i];
            t[i] = (c >= 0x20 && c < 0x7F) ? c : ' ';
        }
        t[20] = '\0';
        vo_color("36m"); vo_s(t); vo_color("32m");
    }
    vo_s(" ord "); vo_u(order + 1, 2); vo_s("/"); vo_u(song.n_orders, 2);
    vo_s(" pat "); vo_u(pat + 1, 2);
    vo_s(" row "); vo_u(row, 2);
    vo_s(" spd "); vo_u(speed, 2);
    vo_s(" "); vo_u(tempo, 3); vo_s("bpm");
    vo_s(" "); vo_u(sec / 60u, 2); vo_s(":"); vo_u(sec % 60u, 2);
    if (paused) { vo_color("33m"); vo_s(" ||"); vo_color("32m"); }
    vo_padline();
    vo_color("0m"); vo_cp(0x2551);

    //строки 2-3: VU каналов + инструмент + нота (2 канала на строку)
    for (i = 0; i < 2; i++)
    {
        vo_cup(viz_top + 3 + (int32_t)i, 1);
        vo_color("32m"); vo_cp(0x2551);
        for (ch = 2u * i; ch < 2u * i + 2u && ch < song.n_ch; ch++)
        {
            uint32_t lvl = (viz_peak[ch] * 40u) / 4096u;
            if (lvl > 40u) lvl = 40u;
            vo_s("ch"); vo_u(ch + 1u, 1); vo_s(" ");
            vo_color(lvl > 34u ? "31m" : (lvl > 26u ? "33m" : "32m"));
            vo_bar(lvl, 10);
            vo_color("32m");
            vo_s(" ");
            if (viz_inst[ch]) vo_u_hex(viz_inst[ch], 2);
            else vo_s("--");
            vo_s(" ");
            if (viz_note[ch]) vo_note(viz_note[ch]);
            else vo_s("---");
            vo_s(" ");
            if (ch == 2u * i) { vo_cp(0x2502); }    //│
        }
        vo_padline();
        vo_color("0m"); vo_cp(0x2551);
    }

    //строки 4-5: осциллограф мастер-сигнала (верхняя/нижняя половины)
    {
        uint32_t N = viz_w - 2u;
        uint32_t step = VIZ_BUF_N / N;
        uint32_t topv[VIZ_MAXW], botv[VIZ_MAXW];
        for (i = 0; i < N; i++)
        {
            int32_t vmax = -32768, vmin = 32767;
            uint32_t j;
            for (j = 0; j < step; j++)
            {
                uint32_t idx = (viz_buf_head + i * step + j - VIZ_BUF_N)
                               & (VIZ_BUF_N - 1u);
                int32_t v = viz_buf[idx];
                if (v > vmax) vmax = v;
                if (v < vmin) vmin = v;
            }
            {
                int32_t T = 48;
                int up = vmax >= T, dn = vmin <= -T;
                if (up && dn)   { topv[i] = 0x2588; botv[i] = ' '; }   //█ через две
                else if (up)    { topv[i] = 0x2580; botv[i] = ' '; }   //▀
                else if (dn)    { topv[i] = ' ';    botv[i] = 0x2584; }//▄
                else if ((vmax >= T / 4) || (vmin <= -T / 4))
                                { topv[i] = 0x00B7; botv[i] = ' '; }   //·
                else            { topv[i] = ' ';    botv[i] = ' '; }
            }
        }
        vo_cup(viz_top + 5, 1);
        vo_color("32m"); vo_cp(0x2551); vo_color("36m");
        for (i = 0; i < N; i++) vo_cp(topv[i]);
        vo_color("32m"); vo_padline(); vo_color("0m"); vo_cp(0x2551);
        vo_cup(viz_top + 6, 1);
        vo_color("32m"); vo_cp(0x2551); vo_color("36m");
        for (i = 0; i < N; i++) vo_cp(botv[i]);
        vo_color("32m"); vo_padline(); vo_color("0m"); vo_cp(0x2551);
    }

    //строка 6: спектр, 8 полос по 6 ячеек
    vo_cup(viz_top + 7, 1);
    vo_color("32m"); vo_cp(0x2551); vo_s("SPC ");
    for (i = 0; i < 8; i++)
    {
        vo_u(i + 1u, 1);
        vo_bar(viz_band[i], 6);
        vo_cp(' ');
    }
    vo_padline();
    vo_color("0m"); vo_cp(0x2551);

    //строка 7: подсказки
    vo_cup(viz_top + 8, 1);
    vo_color("32m");
    vo_cp(0x255A); vo_cp(0x2550);                    //╚═
    vo_s("[ Esc/Q/Ctrl+C - выход · пробел - пауза · L - цикл · +/- - громкость ]");
    for (i = 0; viz_line_cells < viz_w; i++) vo_cp(0x2550);
    vo_color("0m"); vo_cp(0x255D);                   //╝

    viz_write(viz_out, viz_out_n);
}

//Перевод строки после рамки, чтобы промпт шелла начался ниже
static void viz_finish(void)
{
    if (viz_on)
    {
        viz_write("\x1b[0m\n", 5);
        viz_on = 0;
    }
}

//Перевод курсора в строку сообщений под рамкой (для printf во время игры:
//«paused», громкость, ^C — иначе они печатались поверх строки-футера)
static void viz_msg_goto(void)
{
    if (!viz_on) return;
    vo_out_reset();
    vo_cup(viz_top + VIZ_ROWS + 1, 1);
    vo_color("0m");
    vo_cp(0x1B); vo_cp('['); vo_cp('0'); vo_cp('K');   //EL: стереть строку
    viz_write(viz_out, viz_out_n);
}

//Резервирование места под рамку и запоминание якоря
static void viz_setup(void)
{
#ifdef MODPLAY_HOST_TEST
    viz_cols = 80; viz_rows = 25;
#else
    {
        uint32_t cw = 8, chh = 8;
        u_get_console_geometry(&viz_cols, &viz_rows, &cw, &chh);
    }
#endif
    if (viz_cols < 50 || viz_rows < VIZ_ROWS + 2) return;   //не влезает
    viz_w = viz_cols - 2u;
    if (viz_w > VIZ_MAXW) viz_w = VIZ_MAXW;
#ifndef MODPLAY_HOST_TEST
    {
        uint32_t cx = 0, cy = 0;
        int guard = VIZ_ROWS + 4;
        while (guard-- > 0)
        {
            u_get_console_pos(&cx, &cy);
            if ((int32_t)cy + VIZ_ROWS < (int32_t)viz_rows) break;
            viz_write("\n", 1);       //докручиваем экран
        }
        u_get_console_pos(&cx, &cy);
        viz_top = (int32_t)cy;
    }
#else
    viz_top = 0;
#endif
    s_zero8((void *)viz_peak, sizeof(viz_peak));
    s_zero8((void *)viz_note, sizeof(viz_note));
    s_zero8((void *)viz_inst, sizeof(viz_inst));
    viz_buf_head = 0;
    viz_agc = 1;
    for (uint32_t i = 0; i < 8; i++) viz_band[i] = 0;
    viz_on = 1;
}



//Раскладка панорамы: 4 канала — амиговская 0,3 влево / 1,2 вправо,
//остальные — линейное распределение
static void player_init(void)
{
    uint32_t i;

    //шаг Q16 для периода 1: (8363*428)*2^16 / rate
    base_q16 = udiv64((uint64_t)C5_BASE << 16, out_rate);
    frames_per_tick = (out_rate * 5u + tempo) / (tempo * 2u);  //rate*5/(BPM*2)
    if (!frames_per_tick) frames_per_tick = 1;

    for (i = 0; i < song.n_ch; i++)
    {
        mod_chan_t *c = &chan[i];
        s_zero8((void *)c, sizeof(mod_chan_t));
        c->cut_tick = -1;
        c->delay_tick = -1;
        cur_smp[i] = 1;
        if (song.n_ch == 4)
        {
            uint32_t pan = (i == 0 || i == 3) ? 0 : 256;
            c->panR = pan;
            c->panL = 256u - pan;
        }
        else if (song.n_ch > 1)
        {
            uint32_t pan = (256u * i) / (song.n_ch - 1u);
            c->panR = pan;
            c->panL = 256u - pan;
        }
        else { c->panL = 128; c->panR = 128; }
    }

    order = 0;
    row = 0;
    tick_in_row = 0;
    tick_acc = 0;
    jump_pending = break_pending = 0;
    loop_back_pending = 0;
    loop_active = 0;
    row_delay = 0;
    row_repeat = 0;
    song_ended = 0;
}

//==========================================================================
//  Ввод-вывод: ОС (uaudio) / хостовый стенд (WAV)
//==========================================================================

#ifndef MODPLAY_HOST_TEST

//---- ОС: загрузка файла через VFS ----
static uint8_t *load_file(const char *path, uint32_t *size)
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

    buf = (uint8_t *)malloc(st.size + 1);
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

//---- ОС: обертки аудио (uaudio) ----
static int os_audio_init(void)
{
    return audio_init();
}

//Конфигурация стерео/моно. 0 = успех.
static int os_audio_configure(uint32_t rate)
{
    if (audio_configure(rate, 2, SND_FMT_S16_LE) == 0) { out_ch = 2; return 0; }
    if (audio_configure(rate, 1, SND_FMT_S16_LE) == 0) { out_ch = 1; return 0; }
    return -1;
}

static void os_audio_start(void) { audio_start(); }

//Блокирующая запись в кольцо (audio_play сам ждет места)
static int os_play(const void *buf, uint32_t bytes)
{
    return audio_play(buf, bytes);
}

static uint32_t os_buf_bytes(void)
{
    snd_uctl_t *c = audio_ctl();
    return c ? c->buf_bytes : 4096u;
}

static void os_audio_finish(void)
{
    audio_drain();
    audio_stop();
    audio_shutdown();
}

//Клавиатура: дренаж очереди событий независимо от типа (нажатие/отпускание),
//иначе отпускания забивают кольцо драйвера и нажатия теряются.
//Ctrl отслеживаем сами (RAW-режим не переводит модификаторы):
//Ctrl+C — аварийный выход, как в консоли.
static uint8_t kbd_ctrl_down = 0;

//Финальный дренаж: события, прилетевшие между последним опросом и выходом
//(отпускания, автоповтор ESC/Ctrl+C), не должны долетать до шелла — иначе
//он вставит управляющий символ в командную строку, консоль напечатает его
//как «←», и следующий CUP промпта отрисуется буквами («←[70;12H»)
static void kbd_drain(void)
{
    while (u_read_scancode()) { }
}

static void os_poll_keys(void)
{
    for (;;)
    {
        uint32_t ev = u_read_scancode();
        uint32_t sc, type;
        if (!ev) break;
        sc   = ev & 0x7Fu;
        type = (ev >> 8) & 0xFFu;
        if (sc == 0x1D)                       //Ctrl нажат/отпущен
        {
            kbd_ctrl_down = (type == 1);
            continue;
        }
        if (type != 1) continue;              //отпускание — только выплюнуть
        if (kbd_ctrl_down && sc == 0x2E)      //Ctrl+C — выход
        {
            song_ended = 1;
            opt_loop = 0;
            viz_msg_goto();
            printf("modplay: ^C");
            continue;
        }
        if (sc == 0x01 || sc == 0x10)         //ESC или Q
        {
            song_ended = 1;
            opt_loop = 0;
        }
        else if (sc == 0x39 || sc == 0x19)    //пробел или P
        {
            paused = paused ? 0 : 1;
            viz_msg_goto();
            printf("modplay: %s", paused ? "paused" : "resume");
        }
        else if (sc == 0x26)                  //L — зацикливание
        {
            opt_loop = opt_loop ? 0 : 1;
            viz_msg_goto();
            printf("modplay: loop %s", opt_loop ? "on" : "off");
        }
        else if (sc == 0x0C)                  //минус
        {
            if (master_q8 > 64) master_q8 -= 32;
            viz_msg_goto();
            printf("modplay: volume %d pct", master_q8 * 100u / 256u);
        }
        else if (sc == 0x0D)                  //плюс
        {
            if (master_q8 < 512) master_q8 += 32;
            viz_msg_goto();
            printf("modplay: volume %d pct", master_q8 * 100u / 256u);
        }
    }
}

#else /* MODPLAY_HOST_TEST */

//---- хост: файл через stdio ----
static uint8_t *load_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return 0; }
    buf = (uint8_t *)malloc((size_t)n);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); return 0; }
    fclose(f);
    *size = (uint32_t)n;
    return buf;
}

//---- хост: WAV-писатель вместо uaudio ----
static FILE *host_wav = 0;
static uint32_t host_pcm = 0;
static const char *host_wav_path = "/tmp/modplay_out.wav";

static int os_audio_init(void) { return 0; }

static int os_audio_configure(uint32_t rate)
{
    uint8_t hdr[44];
    out_rate = rate;
    out_ch = 2;
    host_wav = fopen(host_wav_path, "wb");
    if (!host_wav) { fprintf(stderr, "cannot open wav\n"); return -1; }
    s_zero8((void *)hdr, 44);
    memcpy(hdr, "RIFF", 4);
    memcpy(hdr + 8, "WAVEfmt ", 8);
    hdr[16] = 16;               //fmt chunk size
    hdr[20] = 1;                //PCM (format tag, LE)
    hdr[22] = 2;                //channels
    memcpy(hdr + 24, &rate, 4); //sample rate
    {
        uint32_t br = rate * 4u;    //byte rate: rate * 2 канала * 2 байта
        memcpy(hdr + 28, &br, 4);
    }
    hdr[32] = 4;                //block align
    hdr[34] = 16;               //bits
    memcpy(hdr + 36, "data", 4);
    fwrite(hdr, 1, 44, host_wav);
    return 0;
}

static void os_audio_start(void) {}

static int os_play(const void *buf, uint32_t bytes)
{
    fwrite(buf, 1, bytes, host_wav);
    host_pcm += bytes;
    return 0;
}

static uint32_t os_buf_bytes(void) { return 4096u; }

static void os_audio_finish(void)
{
    uint32_t riff = 36u + host_pcm;
    if (host_wav)
    {
        fseek(host_wav, 4, SEEK_SET);
        fwrite(&riff, 4, 1, host_wav);
        fseek(host_wav, 40, SEEK_SET);
        fwrite(&host_pcm, 4, 1, host_wav);
        fclose(host_wav);
        host_wav = 0;
        fprintf(stderr, "wav written: %s (%u bytes pcm)\n", host_wav_path, host_pcm);
    }
}

static void os_poll_keys(void) {}

#endif /* MODPLAY_HOST_TEST */

//==========================================================================
//  Главный цикл воспроизведения
//==========================================================================

static int run_playback(void)
{
    //кусок 256 кадров: стерео 1024 байта, моно 512
    static int16_t bounce[256 * 2];
    const uint32_t chunk_frames = 256;
    uint32_t fbytes = out_ch * 2u;
    uint32_t fed = 0;
    uint32_t preload = os_buf_bytes() * 2u;
    uint32_t next_report = out_rate;      //отчет раз в секунду (в кадрах)
    uint32_t next_viz = 0;                //кадр визуализации раз в ~100 мс
    uint32_t mixed_total = 0;
    int started = 0;

    if (!opt_noviz) viz_setup();

    while (!song_ended)
    {
        uint32_t n, bytes;

        if (paused)
        {
            //пауза: микшер заморожен, в кольцо льется тишина, чтобы DMA
            //не опустошился (позиции не сбрасываются — в отличие от стопа)
            s_zero8((void *)bounce, chunk_frames * fbytes);
            if (os_play((const void *)bounce, chunk_frames * fbytes) != 0) return -1;
            os_poll_keys();
            continue;
        }

        n = mix_frames(bounce, chunk_frames);
        bytes = n * fbytes;
        if (os_play((const void *)bounce, bytes) != 0)
        {
            printf("modplay: audio_play failed\n");
            return -1;
        }
        fed += bytes;
        mixed_total += n;
        viz_mixed_frames = mixed_total;

        if (!started && fed >= preload)
        {
            os_audio_start();
            started = 1;
        }

        os_poll_keys();

        if (viz_on && mixed_total >= next_viz)
        {
            draw_viz();
            s_zero8((void *)viz_peak, sizeof(viz_peak));
            next_viz += out_rate / 10u;
        }
        else if (!viz_on && mixed_total >= next_report)
        {
            uint32_t total_rows = song.n_orders * 64u;
            uint32_t done_rows = order * 64u + row;
            printf("modplay: ord %d/%d row %d  %d pct\n",
                   order + 1, song.n_orders, row,
                   (done_rows * 100u) / (total_rows ? total_rows : 1u));
            next_report += out_rate;
        }
    }
    viz_finish();
    return 0;
}

//==========================================================================
//  main
//==========================================================================

int main(int argc, char *argv[])
{
    const char *path = 0;
    uint32_t opt_rate = 44100;
    uint8_t *modbuf;
    uint32_t fsize = 0;
    int i;

    for (i = 1; i < argc; i++)
    {
        if (s_eq(argv[i], "-loop") || s_eq(argv[i], "-l")) opt_loop = 1;
        else if (s_eq(argv[i], "-info")) opt_info = 1;
        else if (s_eq(argv[i], "-noviz")) opt_noviz = 1;
        else if (s_eq(argv[i], "-wav") && i + 1 < argc)
        {
#ifdef MODPLAY_HOST_TEST
            host_wav_path = argv[++i];
#else
            i++;
#endif
        }
        else if (s_eq(argv[i], "-vol") && i + 1 < argc)
        {
            int ok;
            uint32_t v = parse_dec(argv[++i], &ok);
            if (ok) master_q8 = (uint32_t)clampi((int32_t)(v * 256u / 100u), 25, 512);
        }
        else if (s_eq(argv[i], "-rate") && i + 1 < argc)
        {
            int ok;
            uint32_t v = parse_dec(argv[++i], &ok);
            if (ok && v >= 8000 && v <= 48000) opt_rate = v;
        }
        else if (argv[i][0] != '-' && !path) path = argv[i];
    }

    if (!path)
    {
        printf("usage: modplay [-loop] [-info] [-noviz] [-vol N] [-rate N] file.mod\n");
        return 1;
    }

    modbuf = load_file(path, &fsize);
    if (!modbuf)
    {
        printf("modplay: cannot load file\n");
        return 1;
    }
    if (mod_load(modbuf, fsize, &song) != 0)
    {
        printf("modplay: not a valid MOD file\n");
        return 1;
    }

    mod_print_info();
    if (opt_info) return 0;

    if (os_audio_init() != 0)
    {
        printf("modplay: no audio driver\n");
        return 1;
    }
    if (os_audio_configure(opt_rate) != 0)
    {
        printf("modplay: audio configure failed\n");
        return 1;
    }
#ifndef MODPLAY_HOST_TEST
    {
        snd_uctl_t *ctl = audio_ctl();
        if (ctl) out_rate = ctl->rate;    //драйвер мог поджать частоту
    }
#endif

    player_init();

#ifndef MODPLAY_HOST_TEST
    u_kbd_set_mode(1);   //RAW: читать сканкоды событий
#endif

    printf("modplay: playing (ESC/Ctrl+C exit, space pause, +/- volume, L loop)\n");
    if (run_playback() != 0)
    {
#ifndef MODPLAY_HOST_TEST
        kbd_drain();
        u_kbd_set_mode(0);
#endif
        os_audio_finish();
        return 1;
    }

#ifndef MODPLAY_HOST_TEST
    kbd_drain();          //события после последнего опроса — не для шелла
    u_kbd_set_mode(0);
#endif
    os_audio_finish();
    printf("modplay: done\n");
    return 0;
}
