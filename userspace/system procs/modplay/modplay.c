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

//modplay — проигрыватель трекерной музыки в формате ProTracker MOD.
//
//Формат:
//Самый распространенный из трекерных (Amiga, 1987+):
//Заголовок (название, таблица сэмплов 15 или 31 инструмент по 30 байт, таблица
//ордеров на 128 позиций), 4-байтовые ячейки паттернов (номер сэмпла,
//период ноты, эффект, параметр), данные сэмплов — знаковый 8-битный PCM.
//
//Читает:
//15-инструментальные модули (Ultimate SoundTracker, без сигнатуры,
//детект валидностью первого паттерна) и 31-инструментальные по сигнатуре
//("M.K.", "M!K!", "FLT4/8", "NCHN", "NNCH", "NNCN", "OCTA", "CD81", "OKTA",
//"TDZn") — от 1 до 32 каналов.
//
//Эффекты ProTracker:
//0 arpeggio, 1/2 portamento up/down, 3/5 tone
//portamento, 4/6 vibrato, 7 tremolo, 8 панорама (PC-расширение), 9 sample
//offset, A volume slide, B order jump, C volume, D pattern break,
//E-семейство (1/2 fine port, 3 glissando, 4/7 формы волны, 5 finetune,
//6 pattern loop, 9 retrigger, A/B fine volume, C cut, D delay, E pattern
//delay), F speed/tempo.
//Периоды зажимаются в 113..907 (диапазон таблиц ProTracker).
//Циклы сэмплов из одних нулевых байт отключаются - многие конвертеры пишут "без цикла" как ll = 1
//слово при старте 0, и зацикленные нулевые байты глушат канал навсегда
//
//Микшер:
//Чисто целочисленный (без FPU и 64-битного деления — i386 без libgcc),
//фазовый шаг сэмпла в фиксированной точке Q16:
//  inc = (8363*428)*2^16 / (rate * период)
//финтюн и арпеджио — умножением на зашитые таблицы 2^(f/96) и 2^(k/12)
//(финтюн MOD: 4 бита -8..+7, шаг 1/8 полутона).
//Период 428 (C-2) соответствует традиционным 8363 Гц записи сэмпла.
//4 канала — амиговская раскладка 0,3 влево / 1,2 вправо; больше 4 — линейное распределение.
//
//Антиклик:
//громкость канала — не скачок, а рампа: рабочая громкость едет к цели
//линейно (~2 мс на полный ход), поэтому Cxx/ECx/Axy не щелкают;
//При перезапуске сэмпла прежний звук дорисовывается "призраком",
//затухая за те же ~2 мс (crossfade), новый звук везжает рампой от нуля;
//Нецикличный сэмпл на конце не обрывается — канал держит последний байт
//и затухает;
//Позиция сэмпла едет и при нулевой громкости (как в PT - иначе возврат громкости
//слайдом продолжает сэмпл с устаревшей позиции);
//В конце трека все каналы затухают, не режутся.
//
//Фильтр (эмуляция выходного фильтра Amiga, модель A500/A1200):
//Статический RC-каскад 6 дБ/окт со срезом ~4.9 кГц (всегда при включенном фильтре)
//плюс "LED"-каскад 12 дБ/окт с суммарным срезом ~3.3 кГц
//(аппроксимация Баттерворта двумя одинаковыми RC-звеньями со сдвинутым
//срезом 5088 Гц: 3275/0.6436 — суммарные -3 дБ на 3.3 кГц).
//Коэффициент звена k = 1 - exp(-2*pi*fc/fs), экспонента — рядом, без libm.
//LED управляется эффектом E0x (E00 включить, E01 выключить — LED амиги,
//все прочие значения клампятся к выключенному), клавишей F и опцией
//-nofilter (гасит все каскады).
//Состояния звеньев считаются всегда, даже при обходе — переключения без щелчков.
//По умолчанию фильтр включен:
//Модули писались под фильтрованный звук настоящей машины.
//
//Вывод:
//Общая для SefetOS аудио-библиотека uaudio (стерео S16_LE 44.1 кГц или -rate, при отказе — моно;
//Кольцо семплов пополняется кусками по 256 кадров, старт после двух залитых буферов);
//POSIX/Windows — OSS /dev/dsp либо WAV-файл (-wav FILE, по умолчанию modplay-out.wav;
//вывод в реальном времени, -fast - быстрый рендер без выдерживания темпа).
//
//Плейлист:
//В плейлист попадают все файлы, перечисленные в командной строке;
//Каталог в командной строке добавляет свои .mod-файлы первого уровня
//(с параметром -r — рекурсивно, глубина до 8, скрытые записи пропускаются, имена сортируются).
//Клавиши [ и ] - предыдущий/следующий трек.
//
//Кроссплатформенность:
//Ядро modplay.c не знает о платформе и зовет только обертки mp_* из include/mp_platform.h.
//Платформенные модули:
//sefet/mp_sefet.c (SefetOS, собирается build.sh с флагом -DSEFET_OS),
//posix/mp_posix.c (Linux/BSD/macOS),
//posix/mp_win.c (Windows/mingw64);
//точки входа — sefet/main_sefet.c и posix/main_posix.c,
//обе вызывают mp_main(). Сборка под POSIX/Windows — через Makefile в папке (MinGW64 для Windows).
//
//Клавиатура на SefetOS — RAW-режим (u_kbd_set_mode(1)):
//Очередь подчищается от событий независимо от типа (нажатие/отпускание)
//Перед выходом очередь подчищается еще раз, чтобы автоповтор Esc/Ctrl+C не долетел
//до оболочки (иначе туда мусор прилетит).
//
//Визуализация:
//При старте экран заливается черным — фон \x1B[40m взводится до \x1B[2J,
//тогда kconsole закрашивает fill_rect'ом вместо возврата обоев;
//окно подгоняется под терминал через mp_get_geometry() (u_get_console_geometry).
//По завершении \x1B[0m + \x1B[2J восстанавливает обои.
//Каждая строка кадра — CUP + контент (до cols-1 ячейки) + \x1B[K:
//Секции (высоты адаптируются под размер терминала):
//  — В шапке: Название, ORD/PAT/ROW/SP/BPM, часы + оценка длины, индикаторы LOOP/PAUSE,
//    строка громкости VOL
//  — VU-столбики по каждому каналу + номер инструмента и нота
//  — Просмотр паттерна: Строки вокруг текущей, ноты и инструменты,
//    текущая строка подсвечена белым, опорные (кратны 4) — голубым;
//  — Панель плейлиста справа в верхней половине (если список не пуст);
//  — Осциллограф мастер-сигнала из кольца моно-суммы:
//    Огибающая колонок с автогейном, тишину показывает пунктир по центру;
//  — 8-полосный спектр-анализатор (Winamp-стиль):
//    целочисленный FFT на 128 точек с окном Ханна, AGC, спадание полос и пик-маркеры;
//    осциллограф и спектр берутся из сигнала после фильтра — показывают то, что реально слышно.
//
//Управление:
//ESC/Q/Ctrl+C — выход, пробел/P — пауза, +/- — громкость,
//L — зацикливание трека, F — фильтр Amiga вкл/выкл,
//[ и ] — предыдущий/следующий трек плейлиста,
//стрелки вверх/вниз и Enter — выбор из панели (только визуализация).

//Сообщения (пауза/громкость/цикл/смена трека) рисуются в строке футера,
//не поверх кадра.

//Опции: modplay [-noviz] [-r] [-loop] [-info] [-vol N]
//[-rate N] [-nofilter] [-wav FILE] [-fast] [--help] файл.mod [файл2.mod | каталог...]

#include <stdint.h>
#include <stdarg.h>
#include "include/mp_platform.h"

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

//  Служебная математика и мини-строки (i386, без libgcc)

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

//exp(-a) в Q16 для a = 0..4 (a задано в Q16). Без libm: ряд Тейлора
//на a/16 (сходимость за несколько членов) + 4 квадратирования —
//(e^(-a/16))^16.
//64-битное умножение — расширение 32x32, GCC на i386 делает его инлайном без libgcc.
static uint32_t exp_neg_q16(uint32_t a_q16)
{
    uint32_t x    = a_q16 >> 4;          //a/16: при a <= 4 получаем x <= 0.25
    uint32_t num  = 1u << 16;            //числитель члена ряда: x^i в Q16
    uint32_t fact = 1;                   //i!
    uint32_t term, sum = 1u << 16;
    int      i, neg = 1;                 //первый вычитаемый член (-x)
    for (i = 1; i <= 7; i++)
    {
        num  = (uint32_t)(((uint64_t)num * x) >> 16);
        fact *= (uint32_t)i;
        term = num / fact;
        sum  = neg ? sum - term : sum + term;
        neg  ^= 1;
    }
    for (i = 0; i < 4; i++)
        sum = (uint32_t)(((uint64_t)sum * sum) >> 16);   //в 16-ю степень
    return sum;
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

static uint32_t s_len(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

//Сравнение строк без учета регистра (только ASCII — этого достаточно для ".mod" и сортировки имен в плейлисте)
static int s_cicmp(const char *a, const char *b)
{
    while (*a && *b)
    {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return (uint8_t)ca < (uint8_t)cb ? -1 : 1;
        a++; b++;
    }
    if (!*a && !*b) return 0;
    return *a ? 1 : -1;
}

//Оканчивается ли имя на ".mod" (регистр не важен)
static int s_is_mod_name(const char *name)
{
    uint32_t n = s_len(name);
    if (n < 4) return 0;
    return s_cicmp(name + n - 4, ".mod") == 0;
}

//Последний компонент пути ('/' и '\\' — разделители)
static const char *s_basename(const char *path)
{
    const char *b = path;
    uint32_t i;
    for (i = 0; path[i]; i++)
        if (path[i] == '/' || path[i] == '\\') b = path + i + 1;
    return b;
}

//Текстовый вывод (noviz, справка, ошибки) через платформенную обертку
static void tputs(const char *s)
{
    mp_console_write(s, s_len(s));
}

//Мини-printf: Только %s %d %u %c %%.
//Ядро собирается одинаково на всех платформах, поэтому свои преобразования вместо системного printf.
static void tprintf(const char *fmt, ...)
{
    char buf[512];
    uint32_t n = 0;
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    while (*fmt && n < sizeof(buf) - 1)
    {
        if (*fmt == '%')
        {
            fmt++;
            if (*fmt == 's')
            {
                const char *s = __builtin_va_arg(ap, const char *);
                while (*s && n < sizeof(buf) - 1) buf[n++] = *s++;
            }
            else if (*fmt == 'd')
            {
                int32_t v = __builtin_va_arg(ap, int32_t);
                uint32_t uv;
                char tmp[12];
                int neg = 0, t = 0;
                if (v < 0) { neg = 1; uv = (uint32_t)(-(v + 1)) + 1u; }
                else uv = (uint32_t)v;
                if (!uv) tmp[t++] = '0';
                while (uv) { tmp[t++] = (char)('0' + uv % 10u); uv /= 10u; }
                if (neg && n < sizeof(buf) - 1) buf[n++] = '-';
                while (t > 0 && n < sizeof(buf) - 1) buf[n++] = tmp[--t];
            }
            else if (*fmt == 'u')
            {
                uint32_t v = __builtin_va_arg(ap, uint32_t);
                char tmp[12];
                int t = 0;
                if (!v) tmp[t++] = '0';
                while (v) { tmp[t++] = (char)('0' + v % 10u); v /= 10u; }
                while (t > 0 && n < sizeof(buf) - 1) buf[n++] = tmp[--t];
            }
            else if (*fmt == 'c')
            {
                buf[n++] = (char)__builtin_va_arg(ap, int);
            }
            else if (*fmt == '%')
            {
                buf[n++] = '%';
            }
            else
            {
                buf[n++] = '%';
                if (*fmt && n < sizeof(buf) - 1) buf[n++] = *fmt;
            }
            if (*fmt) fmt++;
        }
        else buf[n++] = *fmt++;
    }
    __builtin_va_end(ap);
    buf[n] = '\0';
    tputs(buf);
}

//  Структуры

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

//"Призрачный" голос:
//Копия состояния канала на момент перезапуска сэмпла.
//Дорисывается поверх нового голоса, затухая за ~2 мс — crossfade гасит
//щелчок обрыва старого сэмпла (иначе скачок сэмпл*громкость дает щелчок).
typedef struct
{
    const uint8_t *data;
    uint32_t       len, loop_start, loop_len;
    uint8_t        loop_type;
    int8_t         dir;
    int32_t        pos;                 //замороженная позиция старого голоса
    uint32_t       frac;
    uint32_t       inc_int, inc_frac;   //шаг старого голоса (со старым периодом)
    uint32_t       vol;                 //громкость Q8, линейно едет к нулю
    uint32_t       panL, panR;
} mod_ghost_t;

typedef struct
{
    //голос
    uint8_t        playing;
    uint8_t        dying;               //хвост: Сэмпл кончился/трек завершен —
                                        //держим байт и затухаем, не обрываем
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
    uint32_t       rvol;               //рабочая громкость Q8 (0..64<<8): рампой
                                        //едет к mixvol<<8 — громкостные скачки
                                        //становятся ~2 мс слайдами (антиклик)
    uint32_t       vol_up, vol_down;   //слайд Axy/5xy/6xy за тик
    uint32_t       panL, panR;         //0..256 (panR = панорама, panL = 256-panR)
    int8_t         inst_ft;            //финтюн активного сэмпла (-8..+7)
    mod_ghost_t    ghost;              //затухающий старый голос при перезапуске
    uint8_t        ghost_on;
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

//  Состояние плеера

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
static uint32_t row_delay;            //EEx: Сколько раз повторить строку
static uint8_t  row_repeat;           //строка повторяется — ноты не трогаем
static uint8_t  song_ended;
static uint8_t  song_fading;          //Конец трека: Каналы переводятся в затухание

static uint32_t out_rate = 44100;     //фактическая частота драйвера
static uint32_t out_ch = 2;
static uint32_t master_q8 = 256;      //общая громкость Q8 (256 = 1.0)

//Антиклик: Рампа громкости. Длина ~2 мс (минимум 24 кадра — на низких частотах меньше было бы
//ступенчато), шаг подгоняется под шкалу 64<<8.
static uint32_t ramp_frames;
static uint32_t ramp_step;

//Фильтр Amiga (см. шапку):
//Статический RC ~4.9 кГц + LED-каскад ~3.3 кГц.
//flt_master — общий выключатель (клавиша F, -nofilter);
//flt_led - LED (E0x: E00 = вкл, E01 = выкл, прочие к выкл).
//Состояния 3 звеньев на каждый выходной канал ([0..2] L, [3..5] R)
//считаются всегда - переключение без щелчка, что бы ни происходило со включателями.
#define FLT_W_STATIC 30788u            //2*pi*4900 — срез статического RC
#define FLT_W_LED    31969u            //2*pi*5088 = 2*pi*(3275/0.6436)
static uint32_t flt_master = 1;
static uint32_t flt_led    = 1;
static uint32_t flt_k_static_q8;
static uint32_t flt_k_led_q8;
static int32_t  flt_s[6];

static uint8_t  opt_loop, opt_info, opt_noviz, opt_recursive, paused;
static uint8_t  quit_req;             //ESC/Q/Ctrl+C — закончить весь плейлист
static uint8_t  pl_action;            //переход после конца текущего трека
#define PL_ACT_NONE   0               //естественный конец — просто дальше
#define PL_ACT_NEXT   1               //']' — следующий
#define PL_ACT_PREV   2               //'[' — предыдущий
#define PL_ACT_SELECT 3               //Enter — играть выбранный в панели

static uint32_t cur_smp[32];          //текущий инструмент канала (нота без номера)

static uint32_t viz_mixed_frames;     //смешано кадров всего (для часов визуализации)

//---- Плейлист ----
#define PL_MAX           256          //максимальное число треков
#define PL_PATH_MAX      512          //максимальная длина пути
#define PL_DIR_MAX_DEPTH 8            //глубина рекурсии (-r)

static char     *pl_path[PL_MAX];     //пути (mp_malloc)
static uint32_t  pl_count;            //сколько набралось
static uint32_t  pl_cur;              //индекс играющего трека
static uint32_t  pl_sel;              //курсор выбора в панели
static uint32_t  pl_top;              //первый видимый элемент панели
static uint8_t   pl_msg_full;         //плейлист переполнен — предупредить один раз

static uint8_t  *modbuf;              //буфер текущего модуля
static uint32_t  modbuf_size;

//  Визуализация: Состояние и таблицы
//
//  Полноэкранный режим:
//  При старте экран заливается черным (\x1B[40m до \x1B[2J
//  окно = весь терминал по u_get_console_geometry().
//  Палитра: Синий/ голубой/белый/красный (ANSI 34/36/37/31).
//  По завершении \x1B[0m + \x1B[2J возвращает обои.
//  Каждая строка кадра: CUP + контент (не шире cols-1 ячеек) + \x1B[K -
//  EL добивает хвост фоном и не двигает курсор

#define VIZ_BUF_N 1024         //Кольцо моно-суммы (~23 мс на 44.1 кГц)
#define VIZ_OUT_SIZE 32768     //буфер кадра (худший случай ~20 КБ)

static uint8_t  viz_on;                              //полноэкранный режим активен
static uint32_t viz_cols, viz_rows;                  //геометрия консоли
static int16_t  viz_buf[VIZ_BUF_N];                  //кольцо моно-суммы
static uint32_t viz_buf_head;                        //позиция записи в кольце
static uint32_t viz_peak[32];                        //пик канала за интервал
static uint8_t  viz_inst[32];                        //последний инструмент канала
static uint16_t viz_note[32];                        //период последней ноты
static uint32_t viz_band[8];                         //сглаженные полосы спектра
static uint32_t viz_agc;                             //автогейн спектра
static uint32_t viz_spec_peak[8];                    //пик-маркеры спектра
static uint32_t scope_agc;                           //автогейн осциллографа
static char     viz_out[VIZ_OUT_SIZE];               //буфер кадра
static uint32_t viz_out_n;                           //заполнение буфера кадра

//Дифференциальная перерисовка:
//Кадр рисуется в сетку ячеек, а в консоль уходят только изменившиеся ячейки.
//На медленном VESA это убирает мерцание неподвижных областей
#define VIZ_COL_BLUE   0u
#define VIZ_COL_CYAN   1u
#define VIZ_COL_WHITE  2u
#define VIZ_COL_RED    3u
#define VIZ_COL_SPACE  VIZ_COL_WHITE  //пустая ячейка кадра

static const char *const viz_col_ansi[4] = { "34m", "36m", "37m", "31m" };

typedef struct
{
    uint32_t cp;       //Кодпоинт ячейки
    uint8_t  col;      //Индекс цвета VIZ_COL_*
} viz_cell_t;

static viz_cell_t *viz_cells;                    //текущий кадр
static viz_cell_t *viz_prev;                     //предыдущий кадр (что на экране)
static uint32_t    viz_cur_row, viz_cur_col;     //курсор в сетке, 0-based
static uint8_t     viz_cur_color;                //текущий цвет
static uint32_t    viz_alloc_cols, viz_alloc_rows;

//раскладка (строки консоли, 0-based)
static uint32_t lay_ch_top, lay_ch_rows;             //VU-каналы
static uint32_t lay_ch_per_line, lay_ch_bar;         //каналов на строку / ширина полосы
static uint32_t lay_patt_top, lay_patt_rows;         //просмотр паттерна
static uint32_t lay_patt_ch;                         //каналов в строке паттерна
static uint32_t lay_scope_top, lay_scope_rows;       //осциллограф
static uint32_t lay_spec_top, lay_spec_rows;         //спектр
static uint32_t lay_footer;                          //строка подсказок/сообщений

//транзитное сообщение (пауза/громкость/цикл) — рисуется в строке футера
#define VIZ_MSG_KEEP 25u                    //~2.5 с при 10 кадрах/с
static char     viz_msg[40];
static uint32_t viz_msg_left;

//Панель плейлиста: правая часть верхней половины экрана (0 = скрыта)
static uint32_t lay_pl_x, lay_pl_w, lay_pl_rows;     //колонка, ширина, строки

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
//+22 длина в словах, +24 финтюн, +25 громкость, +26 начало цикла (слова),
//+28 длина цикла (слова).
//Флага цикла в MOD нет — цикл включен, пока длина цикла ненулевая.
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

//Проверка "похоже ли это на паттерн":
//Все ячейки валидны (период 0 или из таблицы, номер сэмпла в диапазоне)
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
        //Ultimate SoundTracker:
        //15 сэмплов, паттерны с 600, сигнатуры нет.
        //Первый паттерн обязан состоять из валидных ячеек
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

    //---- Длина песни, рестарт, ордера ----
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

    //---- Геометрия паттернов и сэмплов ----
    pat_cells = 64u * s->n_ch * 4u;
    data_off = pat_off + s->n_patterns * pat_cells;
    if (data_off > size) return -1;          //Паттерны не влезли — битый файл
    s->pat_base = buf + pat_off;

    //Сэмплы лежат подряд после паттернов, обрезаем по концу файла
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
            //Цикл из одних нулевых байт = "без цикла" в записи многих конвертеров
            //(ll = 1 слово при нулевом старте).
            //Зацикливать тишину бессмысленно — канал молчит, пока ноту не перезапустят;
            //Отключаем, сэмпл доигрывает тело как одноразовый и реально слышен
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

//Оценка длительности в секундах:
//Кол-во строк * скорость / частота тиков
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
    tprintf("modplay: title \"%s\"\n", song.title);
    tprintf("modplay: inst %d, channels %d, orders %d, patterns %d\n",
           song.n_inst, song.n_ch, song.n_orders, song.n_patterns);
    tprintf("modplay: speed %d, tempo %d bpm, length %d min %d sec\n",
           speed, tempo, sec / 60, sec % 60);
}


// Воспроизведение: Инкремент, громкость, запуск ноты

//Значение волны вибрато/тремоло в позиции pos (0 синус, 1 пила, 2 меандр)
static int32_t wave_val(uint32_t pos, uint32_t wave)
{
    uint32_t i = pos & 31u;
    switch (wave & 3u)
    {
        case 1:  return 64 - (int32_t)(i * 4u);  //пила вниз
        case 2:  return (i < 16) ? 64 : -64;     //меандр
        default: return (int32_t)wave_tab[i];    //синус (3 = "случайный" тоже синус)
    }
}

//Пересчет фазового инкремента:
//Ппериод + вибрато, финтюн, арпеджио.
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

//Рабочая громкость канала: Базовая + тремоло, зажата в 0..64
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

//Сохранить старый голос перед перезапуском, если он был слышен.
//Затухает в микшере за ramp_frames кадров, тихий канал (rvol == 0) не щелкает
static void spawn_ghost(mod_chan_t *c)
{
    mod_ghost_t *g;

    if (!c->data) return;
    if (!c->playing && !c->dying) return;
    if (!c->rvol) return;

    g           = &c->ghost;
    g->data     = c->data;
    g->len      = c->len;
    g->loop_start = c->loop_start;
    g->loop_len   = c->loop_len;
    g->loop_type  = c->loop_type;
    g->dir      = c->dir;
    g->pos      = c->pos;
    g->frac     = c->frac;
    g->inc_int  = c->inc_int;
    g->inc_frac = c->inc_frac;
    g->vol      = c->rvol;
    g->panL     = c->panL;
    g->panR     = c->panR;
    c->ghost_on = 1;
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
    c->dying = 0;
    c->rvol  = 0;          //Мягкая атака: Громкость въезжает рампой (антиклик)
    c->dir   = 1;
    c->frac  = 0;
    c->pos   = (int32_t)offset;
    if (c->len == 0 || offset >= c->len) { c->playing = 0; return; }
    c->playing = 1;
}

//Новая нота (или ре-триггер тем же инструментом).
//smpnum 0 = остаётся прежний (и тогда перезапуска сэмпла нет — призрак не нужен)
static void trigger(mod_chan_t *c, uint32_t smpnum, int32_t period, uint32_t offset)
{
    c->period = period;
    c->target_period = 0;
    c->vib_pos = 0;
    c->tre_pos = 0;
    if (smpnum)
    {
        spawn_ghost(c);
        start_sample(c, smpnum, offset);
    }
    update_inc(c);
}

//Пристыковать период к таблице (глиссандо):
//Ближайшая нота таблицы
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

//  Обработка строки и тиков

//Указатель на ячейку канала ch строки row текущего паттерна
static const uint8_t *cell_ptr(uint32_t ch)
{
    uint32_t pat = song.orders[order];
    if (pat >= song.n_patterns) pat = song.n_patterns - 1;
    return song.pat_base + pat * (64u * song.n_ch * 4u)
         + (row * song.n_ch + ch) * 4u;
}

//Команды + ноты одной ячейки (тик 0 каждой строки).
//Громкостные команды (C, EA, EB) применяются после триггера ноты
static void process_cell(uint32_t ch)
{
    const uint8_t *cc = cell_ptr(ch);
    mod_chan_t *c = &chan[ch];
//Раскладка байта 2 ячейки MOD: старший нибл — младшие 4 бита номера сэмпла,
//младший ниббл — номер эффекта (0..15)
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
        case 0x1:  //portamento up: Период уменьшается (питч растет)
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
        case 0x8:  //Панорама 8xx (PC-расширение классического MOD)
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
                case 0x0:  //фильтр (LED): E00 — включен, E01 и прочие — выключен
                    flt_led = lo ? 0u : 1u;
                    break;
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
                        //Маркер начала и счетчик:
                        //только если петля не активна — строка E6x исполняется заново на
                        //каждом витке, и без этой оговорки счетчик сбрасывался бы вечно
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
                case 0x7:  //Форма волны тремоло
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
                default:   //0x8, 0xF — игнорируем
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

    //---- Ноты ----
    if (cmd == 0x3 || cmd == 0x5)
    {
        //tone portamento - инструмент меняется без перезапуска сэмпла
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
                //Сэмпл без ноты: ре-триггер (поведение mikmod/libmodplug)
                if (c->period) trigger(c, smp, c->period, offset);
            }
        }
        else if (period)
        {
            //Нота без сэмпла: последний инструмент канала
            trigger(c, cur_smp[ch], (int32_t)period, offset);
        }
    }

    //Визуализация: Последний инструмент и нота канала (как в шапке FT2)
    if (viz_on)
    {
        viz_inst[ch] = (uint8_t)cur_smp[ch];
        if (period) viz_note[ch] = (uint16_t)period;
    }

    //---- Отложенные громкостные команды ----
    if (pending_vol >= 0)
    {
        //C00 и EC0 — просто громкость 0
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

    //retrigger (E9x): Перезапуск с crossfade и мягкой атакой
    if (c->retrig_speed && tick_in_row &&
        tick_in_row % c->retrig_speed == 0)
    {
        if (c->playing && c->len)
        {
            spawn_ghost(c);
            c->pos = 0; c->frac = 0; c->dir = 1;
            c->rvol = 0;
        }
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

    //tone portamento (3xx/5xx): Движение к цели со скоростью porta_speed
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

    //arpeggio: Инкремент пересчитывается каждый тик (фаза tick_in_row % 3)
    if (c->arp_on) update_inc(c);

    //vibrato: Волна еддет каждый тик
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

    //tremolo: Волна громкости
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
        row_repeat = 1;      //Строка повторится: Ноты и команды не трогаем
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
    else if (break_pending)    //Dxx: Следующий ордер, строка break_row
    {
        nord = order + 1;
        nrow = break_row;
    }
    else if (loop_back_pending)  //E60: Назад на loop_row того же ордера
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

//Один тик движка: Тик 0 — разбор ячеек строки, дальше — эффекты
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


//  Микшер

//Одно RC-звено фильтра: y += (x - y) * k, k в Q8.
//Состояние звена обновляется всегда, независимо от включателей - переключение фильтра
//в любой момент без щелчка.
static int32_t flt_stage(int32_t x, int32_t *st, uint32_t k_q8)
{
    *st += ((x - *st) * (int32_t)k_q8) >> 8;
    return *st;
}

//Цепочка фильтра одного выходного канала (3 состояния: static, led1, led2).
//master выкл — сигнал как есть;
//master вкл — статический RC ~4.9 кГц плюс (если LED горит) два звена с суммарным срезом ~3.3 кГц.
static int32_t flt_process(int32_t x, int32_t *st)
{
    int32_t s = flt_stage(x, &st[0], flt_k_static_q8);
    int32_t l = flt_stage(s, &st[1], flt_k_led_q8);
    l = flt_stage(l, &st[2], flt_k_led_q8);
    if (!flt_master) return x;
    return flt_led ? l : s;
}

//Коэффициент RC-звена для среза, заданного w = 2*pi*fc (Q8):
//k = 1 - exp(-w/fs). Одно 64/32-деление и ряд на настройку.
static uint32_t flt_coeff_q8(uint32_t w)
{
    uint32_t a_q16 = udiv64((uint64_t)w << 16, out_rate);
    uint32_t k_q16 = 65536u - exp_neg_q16(a_q16);
    return (k_q16 + 128u) >> 8;
}

//Генерация frames кадров в out (чередование out_ch каналов S16_LE)
static uint32_t mix_frames(int16_t *out, uint32_t frames)
{
    uint32_t f, ch;
    for (f = 0; f < frames; f++)
    {
        int32_t accL = 0, accR = 0;

        if (song_ended && !song_fading)
        {
            //Конец трека (естественный или смена по клавише):
            //Каналы переводим в затухание — трек уходит плавно, а не обрывом
            song_fading = 1;
            for (ch = 0; ch < song.n_ch; ch++)
                if (chan[ch].playing)
                {
                    chan[ch].playing = 0;
                    chan[ch].dying = 1;
                }
        }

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
            uint32_t fr;

            //---- Призрак: Старый голос затухает поверх нового (crossfade) ----
            if (c->ghost_on)
            {
                mod_ghost_t *g = &c->ghost;
                int32_t s = (int8_t)g->data[g->pos];
                int32_t cv = s * (int32_t)g->vol;
                accL += (cv * (int32_t)g->panL) >> 16;
                accR += (cv * (int32_t)g->panR) >> 16;

                //Шаг позиции старого голоса (циклы — те же)
                fr = g->frac + g->inc_frac;
                g->pos += (int32_t)g->inc_int + (int32_t)(fr >> 16);
                g->frac = fr & 0xFFFFu;
                if (g->loop_len)
                {
                    int32_t ls = (int32_t)g->loop_start;
                    int32_t le = (int32_t)(g->loop_start + g->loop_len);
                    if (g->pos >= le)
                        g->pos = ls + ((g->pos - ls) % (int32_t)g->loop_len);
                }
                else if (g->pos >= (int32_t)g->len)
                    g->pos = (int32_t)g->len - 1;   //держим байт до конца затухания

                if (g->vol > ramp_step) g->vol -= ramp_step;
                else { g->vol = 0; c->ghost_on = 0; }
            }

            //---- Рампа громкости: Рабочий уровень едет к цели ----
            //Шаг ограничен расстоянием до цели
            {
                uint32_t tv = c->playing ? ((uint32_t)c->mixvol << 8) : 0u;
                if (c->rvol < tv)
                {
                    uint32_t d = tv - c->rvol;
                    c->rvol += (d < ramp_step) ? d : ramp_step;
                }
                else if (c->rvol > tv)
                {
                    uint32_t d = c->rvol - tv;
                    c->rvol -= (d < ramp_step) ? d : ramp_step;
                }
            }

            //---- Основной голос ----
            if (c->playing && c->data)
            {
                if (c->rvol)
                {
                    int32_t s = (int8_t)c->data[c->pos];
                    int32_t cv = s * (int32_t)c->rvol;
                    accL += (cv * (int32_t)c->panL) >> 16;
                    accR += (cv * (int32_t)c->panR) >> 16;

                    //Визуализация: Пик канала за интервал (|s| * громкость <= 8192);
                    //Шкала 4096 - Типичный уровень |s|*vol ~ 1500..3000 -> 15..30 из 40
                    if (viz_on)
                    {
                        int32_t a = (s < 0 ? -s : s) * (int32_t)(c->rvol >> 8);
                        if ((uint32_t)a > viz_peak[ch]) viz_peak[ch] = (uint32_t)a;
                    }
                }

                //Шаг позиции - всегда, даже при нулевой громкости:
                //Молчащий канал в PT продолжает играть, и возврат громкости слайдом должен
                //подхватить сэмпл с актуальной позиции
                fr = c->frac + c->inc_frac;
                c->pos += (int32_t)c->inc_int + (int32_t)(fr >> 16);
                c->frac = fr & 0xFFFFu;

                //Циклы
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
                {
                    //Конец нецикличного сэмпла:
                    //Не обрываем, а держим последний байт и затухаем рампой (обрыв звучал бы щелчком)
                    c->pos = (int32_t)c->len - 1;
                    c->playing = 0;
                    c->dying = 1;
                }
            }
            else if (c->dying && c->rvol && c->data)
            {
                //Затухающий хвост: Держим байт, громкость едет к нулю
                int32_t s = (int8_t)c->data[c->pos];
                int32_t cv = s * (int32_t)c->rvol;
                accL += (cv * (int32_t)c->panL) >> 16;
                accR += (cv * (int32_t)c->panR) >> 16;
            }
            else if (c->dying && !c->rvol)
            {
                c->dying = 0;               //хвост отзвучал — канал свободен
            }
        }

        //Вывод: Мастер-громкость, фильтр Amiga и зажим S16.
        //Визуализация (кольцо моно-суммы, осциллограф + спектр) берется
        //из сигнала после фильтра — показываем то, что слышно
        {
            int32_t oL, oR;

            if (out_ch == 2)
            {
                int32_t L = (accL * (int32_t)master_q8) >> 8;
                int32_t R = (accR * (int32_t)master_q8) >> 8;
                L = clampi(L, -32768, 32767);
                R = clampi(R, -32768, 32767);
                oL = flt_process(L, &flt_s[0]);
                oR = flt_process(R, &flt_s[3]);
            }
            else
            {
                int32_t M = ((accL + accR) * (int32_t)master_q8) >> 8;
                M = clampi(M, -32768, 32767);
                oL = oR = flt_process(M, &flt_s[0]);
            }

            if (viz_on)
            {
                int32_t mv = (oL + oR) >> 6;
                if (mv > 32767) mv = 32767;
                else if (mv < -32768) mv = -32768;
                viz_buf[viz_buf_head & (VIZ_BUF_N - 1u)] = (int16_t)mv;
                viz_buf_head++;
            }

            if (out_ch == 2)
            {
                out[0] = (int16_t)oL;
                out[1] = (int16_t)oR;
                out += 2;
            }
            else
            {
                out[0] = (int16_t)oL;
                out += 1;
            }
        }
    }
    return frames;
}

//  Визуализация: Вывод кадра

static void viz_write(const char *buf, uint32_t n)
{
    mp_console_write(buf, n);
}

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


//Декодер UTF-8 для имен из плейлиста:
//Возвращает следующий кодпойнт.
//Имена на ext2 хранятся в UTF-8 — кириллица попадает в шрифт ядра через мост CP866
//(как и текст интерфейса)
static const char *utf8_next(const char *s, uint32_t *cp)
{
    uint8_t b = (uint8_t)s[0];
    if (b < 0x80) { *cp = b; return s + 1; }
    if ((b & 0xE0) == 0xC0 && ((uint8_t)s[1] & 0xC0) == 0x80)
    {
        *cp = ((uint32_t)(b & 0x1F) << 6) | ((uint8_t)s[1] & 0x3F);
        return s + 2;
    }
    if ((b & 0xF0) == 0xE0 && ((uint8_t)s[1] & 0xC0) == 0x80 &&
        ((uint8_t)s[2] & 0xC0) == 0x80)
    {
        *cp = ((uint32_t)(b & 0x0F) << 12) |
              ((uint32_t)((uint8_t)s[1] & 0x3F) << 6) |
              ((uint8_t)s[2] & 0x3F);
        return s + 3;
    }
    *cp = '?';
    return s + 1;
}

static void vo_out_reset(void)
{
    uint32_t i, n;
    viz_cur_row = 0;
    viz_cur_col = 0;
    viz_cur_color = VIZ_COL_SPACE;
    viz_out_n = 0;
    if (viz_cells && viz_cols && viz_rows)
    {
        n = viz_rows * viz_cols;
        for (i = 0; i < n; i++)
        {
            viz_cells[i].cp = ' ';
            viz_cells[i].col = VIZ_COL_SPACE;
        }
    }
}

static void vo_cp(uint32_t cp)
{
    if (viz_cells && viz_cur_row < viz_rows && viz_cur_col < viz_cols)
    {
        viz_cell_t *c = &viz_cells[viz_cur_row * viz_cols + viz_cur_col];
        c->cp = cp;
        //Нормализация: Цвет пробела на вид не влияет (глиф пустой)
        c->col = (cp == ' ') ? VIZ_COL_SPACE : viz_cur_color;
    }
    if (viz_cur_col < viz_cols) viz_cur_col++;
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

//Строка UTF-8: Декодируем в кодпоинты и пишем в сетку
static void vo_s(const char *s)
{
    while (*s)
    {
        uint32_t cp;
        s = utf8_next(s, &cp);
        vo_cp(cp);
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

//Десятичное число с ведущими нулями (часы "04:07", номера строк паттерна)
static void vo_u_z(uint32_t v, uint32_t width)
{
    char tmp[12];
    int t = 0;
    if (!v) tmp[t++] = '0';
    while (v && t < 12) { tmp[t++] = (char)('0' + (v % 10u)); v /= 10u; }
    while ((uint32_t)t < width) { vo_cp('0'); width--; }
    while (t > 0) vo_cp((uint32_t)tmp[--t]);
}

//CUP, 1-based координаты (1;1 — левый верхний угол): Просто курсор в сетке
static void vo_cup(int32_t row1, int32_t col1)
{
    if (row1 < 1) row1 = 1;
    if (col1 < 1) col1 = 1;
    viz_cur_row = (uint32_t)row1 - 1u;
    viz_cur_col = (uint32_t)col1 - 1u;
    if (viz_cur_row >= viz_rows) viz_cur_row = viz_rows ? viz_rows - 1u : 0u;
    if (viz_cur_col >= viz_cols) viz_cur_col = viz_cols ? viz_cols - 1u : 0u;
}

//EL (стирание до конца строки): Заполняем хвост строки пробелами.
//Цвет пробелов не влияет на вид (глиф пустой) - пишем общий VIZ_COL_SPACE,
//чтобы дифф не считал хвост строки изменённым при смене текущего цвета.
static void vo_el(void)
{
    if (!viz_cells || !viz_cols || !viz_rows) return;
    if (viz_cur_row >= viz_rows) return;
    {
        uint32_t col = viz_cur_col;
        while (col < viz_cols)
        {
            viz_cell_t *c = &viz_cells[viz_cur_row * viz_cols + col];
            c->cp = ' ';
            c->col = VIZ_COL_SPACE;
            col++;
        }
    }
}

//Цвет: "34m" синий, "36m" голубой, "37m" белый, "31m" красный
static uint8_t vo_color_index(const char *code)
{
    if (code[0] == '3')
    {
        switch (code[1])
        {
        case '4': return VIZ_COL_BLUE;
        case '6': return VIZ_COL_CYAN;
        case '7': return VIZ_COL_WHITE;
        case '1': return VIZ_COL_RED;
        }
    }
    return VIZ_COL_WHITE;
}

static void vo_color(const char *code)
{
    viz_cur_color = vo_color_index(code);
}

//Полоса с фоном ░: Видно весь диапазон регулировки (громкость)
static void vo_bar_bg(uint32_t level, uint32_t cells)
{
    uint32_t i, full = level >> 2;
    for (i = 0; i < cells; i++)
        vo_cp(i <= full ? 0x2588 : 0x2591);
}

//Название ноты по периоду: Ближайший к таблице ProTracker ("C-3", "F#2"...)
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

//---- Вывод разницы с предыдущим кадром в ANSI ----
//Каждая последовательность (CUP, цвет, UTF-8) пишется в буфер целиком:
//при переполнении буфер сбрасывается в консоль, а ANSI-парсер ядра сохраняет
//состояние между записями, поэтому разрыв между последовательностями безопасен.
static void viz_emit_flush(uint32_t need)
{
    if (viz_out_n + need >= sizeof(viz_out))
    {
        viz_write(viz_out, viz_out_n);
        viz_out_n = 0;
    }
}

//Десятичное число в буфер (вызывающий код зарезервировал место)
static void viz_emit_dec(uint32_t v)
{
    char tmp[12];
    int t = 0;
    if (!v) tmp[t++] = '0';
    while (v && t < 12) { tmp[t++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (t > 0) viz_out[viz_out_n++] = tmp[--t];
}

static void viz_emit_cup(uint32_t row1, uint32_t col1)
{
    viz_emit_flush(24);
    viz_out[viz_out_n++] = 0x1B;
    viz_out[viz_out_n++] = '[';
    viz_emit_dec(row1);
    viz_out[viz_out_n++] = ';';
    viz_emit_dec(col1);
    viz_out[viz_out_n++] = 'H';
}

static void viz_emit_color(uint8_t col)
{
    const char *s;
    if (col >= 4u) col = VIZ_COL_WHITE;
    s = viz_col_ansi[col];
    viz_emit_flush(8);
    viz_out[viz_out_n++] = 0x1B;
    viz_out[viz_out_n++] = '[';
    while (*s) viz_out[viz_out_n++] = *s++;
}

static void viz_emit_cp(uint32_t cp)
{
    viz_emit_flush(4);
    viz_out_n += (uint32_t)utf8_put(viz_out + viz_out_n, cp);
}

//Сравнивает текущий кадр с предыдущим и выводит только изменившиеся ячейки.
//Неподвижные строки (плейлист, шапка, полоса громкости) больше не трогаются.
static void viz_flush_diff(void)
{
    uint32_t row, col, idx;
    uint8_t last_color = 0xFFu;

    if (!viz_cells || !viz_prev || !viz_cols || !viz_rows) return;

    for (row = 0; row < viz_rows; row++)
    {
        col = 0;
        while (col < viz_cols)
        {
            idx = row * viz_cols + col;
            if (viz_cells[idx].cp == viz_prev[idx].cp &&
                viz_cells[idx].col == viz_prev[idx].col)
            {
                col++;
                continue;
            }

            //Начало изменённого участка: CUP и только изменившиеся ячейки
            viz_emit_cup(row + 1u, col + 1u);
            while (col < viz_cols)
            {
                idx = row * viz_cols + col;
                if (viz_cells[idx].cp == viz_prev[idx].cp &&
                    viz_cells[idx].col == viz_prev[idx].col)
                    break;
                if (viz_cells[idx].col != last_color)
                {
                    viz_emit_color(viz_cells[idx].col);
                    last_color = viz_cells[idx].col;
                }
                viz_emit_cp(viz_cells[idx].cp);
                viz_prev[idx] = viz_cells[idx];
                col++;
            }
        }
    }

    if (viz_out_n)
    {
        viz_write(viz_out, viz_out_n);
        viz_out_n = 0;
    }
}

//Целочисленный FFT на 128 точек (radix-2, Q14) -> 8 полос спектра
static void viz_spectrum(void)
{
    int32_t re[128], im[128];
    uint32_t e[8];
    uint32_t i, k, len, maxe = 1;
    static const uint16_t bedge[9] = { 1, 3, 5, 8, 13, 19, 27, 39, 64 };

    //Децимация кольца:
    //128 точек с шагом 8 кадров (окно 1024 кадра) >>9
    for (i = 0; i < 128; i++)
    {
        uint32_t idx = (viz_buf_head + (i << 3) - VIZ_BUF_N) & (VIZ_BUF_N - 1u);
        re[i] = ((int32_t)viz_buf[idx] * (int32_t)viz_win[i]) >> 9;
        im[i] = 0;
    }
    //Битреверс (7 бит)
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
    //Бабочки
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
    //Энергия полос:
    //Средняя |X|^2 по бинам полосы (DC не считаем);
    //Среднее отличает полосы лучше максимума — на барабанных модулях максимум держит все полосы в насыщении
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
    //AGC: Медленно спадающий максимум энергии (без деления на ноль)
    if (maxe > viz_agc) viz_agc = maxe;
    else if (viz_agc > 16) viz_agc -= viz_agc >> 4;
    //Уровни полос 0..24: квадратный корень от относительной энергии —
    //без него тихие полосы почти не видны на фоне громких
    for (k = 0; k < 8; k++)
    {
        //e[k]*576 переполняет uint32 (энергия до ~5e8) — делим через udiv64
        uint32_t rel = udiv64((uint64_t)e[k] * 576u, viz_agc);  //0..576
        uint32_t lvl = 0;
        while (lvl < 24u && (lvl + 1u) * (lvl + 1u) <= rel) lvl++;
        //Инерционное спадание;
        //Вычитание только если есть что вычитать
        if (lvl < viz_band[k])
            lvl = (viz_band[k] >= 2u) ? viz_band[k] - 2u : 0u;
        viz_band[k] = lvl;
    }
}

//  Полноэкранный кадр

// Каждая строка — CUP + контент (не шире cols-1 ячеек) + EL

//Транзитное сообщение:
//Рисуется в строке футера вместо подсказок
static void viz_msg_set(const char *m)
{
    uint32_t i;
    for (i = 0; m[i] && i < sizeof(viz_msg) - 1; i++) viz_msg[i] = m[i];
    viz_msg[i] = '\0';
    if (viz_on) viz_msg_left = VIZ_MSG_KEEP;
}

//Сообщение о громкости: "vol NN%" (число переводим в строку вручную)
static void viz_msg_vol(void)
{
    uint32_t v = master_q8 * 100u / 256u;
    uint32_t i = 0;
    char tmp[4];
    int t = 0;
    viz_msg_set("vol ");
    while (viz_msg[i]) i++;
    if (!v) tmp[t++] = '0';
    while (v && t < 4) { tmp[t++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (t > 0 && i < sizeof(viz_msg) - 6) viz_msg[i++] = tmp[--t];
    viz_msg[i++] = '%';
    viz_msg[i] = '\0';
}

static void draw_viz(void)
{
    uint32_t ch, i, k, r;
    uint32_t pat = song.orders[order];
    if (pat >= song.n_patterns) pat = song.n_patterns - 1;
    uint32_t sec = viz_mixed_frames / out_rate;
    uint32_t C = viz_cols;

    viz_spectrum();
    vo_out_reset();

    //======== Строка 0: Имя модуля и часы ========
    vo_cup(1, 1);
    vo_color("36m"); vo_s("modplay");
    vo_color("34m"); vo_s(" \xC2\xB7 ");
    vo_color("37m");
    for (i = 0; i < 20; i++)
    {
        char c = song.title[i];
        vo_cp((c >= 0x20 && c < 0x7F) ? (uint32_t)c : ' ');
    }
    {
        //Оценка длины по начальным speed/tempo (Fxx в середине песни меняет ее)
        uint32_t total = (song.n_orders * 64u * speed * 5u) / (tempo * 2u);
        uint32_t len = 14u + (opt_loop ? 5u : 0u) + (paused ? 6u : 0u);
        if (C >= 31u + len)
        {
            vo_cup(1, (int32_t)(C - 1u - len) + 1);
            if (opt_loop) { vo_color("31m"); vo_s(" ЦИКЛ"); }
            if (paused)   { vo_color("31m"); vo_s(" ПАУЗА"); }
            vo_color("36m"); vo_cp(' ');
            vo_u_z(sec / 60u, 2); vo_cp(':'); vo_u_z(sec % 60u, 2);
            vo_color("34m"); vo_s(" / ");
            vo_color("36m");
            vo_u_z(total / 60u, 2); vo_cp(':'); vo_u_z(total % 60u, 2);
        }
    }

    //======== Строка 1: состояние + громкость (в верхней части окна) ========
    vo_cup(2, 1);
    vo_color("34m"); vo_s("ORD ");
    vo_color("36m"); vo_u(order + 1u, 2); vo_cp('/'); vo_u(song.n_orders, 2);
    vo_color("34m"); vo_s("  PAT ");
    vo_color("36m"); vo_u(pat + 1u, 2); vo_cp('/'); vo_u(song.n_patterns, 2);
    if (C >= 53u)
    {
        vo_color("34m"); vo_s("  ROW ");
        vo_color("36m"); vo_u(row, 2); vo_s("/64");
    }
    if (C >= 60u)
    {
        vo_color("34m"); vo_s("  SP ");
        vo_color("36m"); vo_u(speed, 2);
    }
    if (C >= 68u)
    {
        vo_color("34m"); vo_cp(' ');
        vo_color("36m"); vo_u(tempo, 3);
        vo_color("34m"); vo_s(" BPM");
    }
    {
        uint32_t vb = 10;
        uint32_t lvl = master_q8 * (vb * 4u) / 512u;
        uint32_t pct = master_q8 * 100u / 256u;
        if (C >= 42u)
        {
            vo_cup(2, (int32_t)(C - 1u - (4u + vb + 1u + 4u)) + 1);
            vo_color("34m"); vo_s("VOL ");
            vo_color("36m"); vo_bar_bg(lvl, vb);
            vo_color("37m"); vo_cp(' '); vo_u(pct, 3); vo_cp('%');
        }
    }

    //======== VU-каналы: Полосы с градиентом, инструмент и нота ========
    for (r = 0; r < lay_ch_rows; r++)
    {
        vo_cup((int32_t)(lay_ch_top + r) + 1, 1);
        for (k = 0; k < lay_ch_per_line; k++)
        {
            uint32_t c = r * lay_ch_per_line + k;
            uint32_t b = lay_ch_bar, lvl;
            if (c >= song.n_ch) break;
            lvl = viz_peak[c] * (b * 4u) / 4096u;
            if (lvl > b * 4u) lvl = b * 4u;
            vo_color("34m");                    //цвет задаем до метки: после CUP
            vo_s("ch"); vo_u(c + 1u, 1); vo_cp(' ');   //цвет от прошлого кадра неизвестен
            for (i = 0; i < b; i++)
            {
                uint32_t f100 = i * 100u / b;         //позиция ячейки, %
                uint32_t rem = (lvl > i * 4u) ? lvl - i * 4u : 0;
                if (!rem) { vo_cp(' '); continue; }   //пустая ячейка — фон красит сам
                vo_color(f100 < 50u ? "34m" :
                         f100 < 75u ? "36m" :
                         f100 < 90u ? "37m" : "31m");
                vo_cp(rem >= 4u ? 0x2588 :
                      rem == 3u ? 0x2593 :
                      rem == 2u ? 0x2592 : 0x2591);
            }
            vo_cp(' ');
            if (viz_inst[c]) { vo_color("36m"); vo_u_hex(viz_inst[c], 2); }
            else             { vo_color("34m"); vo_s("--"); }
            vo_cp(' ');
            if (viz_note[c]) { vo_color("36m"); vo_note(viz_note[c]); }
            else             { vo_color("34m"); vo_s("---"); }
            if (k + 1u < lay_ch_per_line && c + 1u < song.n_ch) vo_cp(' ');
        }
        vo_el();
    }

    //======== Просмотр паттерна: Строки вокруг текущей ========
    //Текущая строка белая, опорные (кратны 4) голубые, остальные синие
    if (lay_patt_rows)
    {
        uint32_t first = row > lay_patt_rows / 2u ? row - lay_patt_rows / 2u : 0;
        if (first + lay_patt_rows > 64u) first = 64u - lay_patt_rows;
        for (r = 0; r < lay_patt_rows; r++)
        {
            uint32_t fr = first + r;
            vo_cup((int32_t)(lay_patt_top + r) + 1, 1);
            vo_color(fr == row ? "37m" : ((fr % 4u) ? "34m" : "36m"));
            vo_u_z(fr, 2); vo_cp(' ');
            for (ch = 0; ch < lay_patt_ch; ch++)
            {
                const uint8_t *cell = song.pat_base +
                    ((pat * 64u + fr) * song.n_ch + ch) * 4u;
                uint32_t period = (((uint32_t)cell[0] & 0x0Fu) << 8) | cell[1];
                uint32_t smp = ((uint32_t)cell[0] & 0xF0u) | (cell[2] >> 4);
                vo_color(fr == row ? "37m" : ((fr % 4u) ? "34m" : "36m"));
                if (period) vo_note(period); else vo_s("---");
                vo_cp(' ');
                if (smp) vo_u_hex(smp, 2); else vo_s("--");
                vo_cp(' ');
            }
            vo_el();
        }
    }


    //======== Панель плейлиста: Правая часть верхней половины ========
    if (lay_pl_w && pl_count)
    {
        uint32_t vis = lay_pl_rows - 1u;      //Первая строка панели — шапка
        uint32_t nm_w = lay_pl_w - 6u;        //Метка+номер+точка+пробел уже заняты
        uint32_t sb_col = 0;
        uint32_t use_sb = (pl_count > vis) ? 1u : 0u;
        if (use_sb) { nm_w--; sb_col = lay_pl_x + lay_pl_w - 1u; }

        //Шапка: PLAYLIST и позиция играющего трека
        vo_cup(3, (int32_t)(lay_pl_x + 1u));
        vo_color("36m"); vo_s("ПЛЕЙЛИСТ");
        vo_color("34m"); vo_cp(' ');
        vo_color("37m"); vo_u(pl_cur + 1u, 1u);
        vo_color("34m"); vo_cp('/'); vo_u(pl_count, 1u);
        vo_el();

        //Строки списка: Все vis строк — пустые гасятся фоном через EL
        for (i = 0; i < vis; i++)
        {
            uint32_t idx = pl_top + i;
            vo_cup((int32_t)(3u + i) + 1, (int32_t)(lay_pl_x + 1u));
            if (idx >= pl_count) { vo_el(); continue; }
            vo_color(idx == pl_cur ? "36m" : "34m");
            vo_cp(idx == pl_cur ? '>' : ' ');
            vo_cp(' ');
            vo_color("36m");
            vo_u(idx + 1u, 2u);
            vo_color("34m"); vo_cp('.'); vo_cp(' ');
            //выбранный — белый, играющий — голубой, остальные — синие
            vo_color(idx == pl_sel ? "37m" : (idx == pl_cur ? "36m" : "34m"));
            {
                const char *nm = s_basename(pl_path[idx]);
                uint32_t w = nm_w;
                while (*nm && w)
                {
                    uint32_t cp;
                    nm = utf8_next(nm, &cp);
                    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) cp = '?';
                    vo_cp(cp);
                    w--;
                }
            }
            vo_el();
        }

        //Ползунок прокрутки в правой колонке панели
        if (use_sb)
        {
            uint32_t span = pl_count - vis;
            uint32_t pos = (vis - 1u) * pl_top / (span ? span : 1u);
            for (i = 0; i < vis; i++)
            {
                vo_cup((int32_t)(3u + i) + 1, (int32_t)(sb_col + 1u));
                vo_color("34m");
                vo_cp(i == pos ? 0x2588 : 0x2591);
            }
        }
    }

    //======== Осциллограф: Огибающая колонок, масштаб по AGC ========
    {
        uint32_t S = lay_scope_rows;
        uint32_t N = C - 2u;
        uint32_t step = VIZ_BUF_N / N;
        static int32_t vmaxs[128], vmins[128];
        uint32_t quiet_row = (S & 1u) ? S / 2u : S / 2u - 1u;
        int32_t half = (int32_t)(S * 4u);
        int32_t A, cur = 0;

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
            vmaxs[i] = vmax; vmins[i] = vmin;
            if (vmax > cur) cur = vmax;
            if (-vmin > cur) cur = -vmin;
        }
        //AGC: Быстрый подъем, медленный спад (пол 1024 — тихий сигнал виден)
        if (cur > (int32_t)scope_agc) scope_agc = (uint32_t)cur;
        else if (scope_agc > 1024u) scope_agc -= scope_agc >> 5;
        A = (scope_agc < 1024u) ? 1024 : (int32_t)scope_agc;

        for (r = 0; r < S; r++)
        {
            vo_cup((int32_t)(lay_scope_top + r) + 1, 1);
            vo_color("36m");
            for (i = 0; i < N; i++)
            {
                int32_t vmax = vmaxs[i], vmin = vmins[i];
                int32_t up8 = vmax * half / A;          //амплитуда вверх, px
                int32_t dn8 = -vmin * half / A;         //вниз, px
                int32_t top = half - up8, bot = half + dn8;
                int32_t ct = (int32_t)r * 8, cb = ct + 8;
                uint32_t g;
                if (vmax < 6 && vmin > -6)  g = ' ';
                else if (top <= ct && bot >= cb) g = 0x2588;  //█ вся ячейка
                else if (bot - top < 8)                       //тонкая волна
                {
                    int32_t mid = (top + bot) >> 1;
                    if (mid >= ct && mid < cb)
                        g = ((mid - ct) < 4) ? 0x2580 : 0x2584;
                    else g = ' ';
                }
                else if (bot > ct && bot < cb) g = 0x2580;    //▀ волнa сверху
                else if (top > ct && top < cb) g = 0x2584;    //▄ волнa снизу
                else                        g = ' ';
                vo_cp(g);
            }
            vo_el();
        }
        //Почти тишина: Пунктир по центру (синий) - ось симметрии волны
        if (cur < 48)
        {
            vo_cup((int32_t)(lay_scope_top + quiet_row) + 1, 1);
            vo_color("34m");
            for (i = 0; i < N; i++) vo_cp(0x00B7);
            vo_el();
        }
    }

    //======== Спектр: Вертикальные полосы, градиент и пик-маркеры ========
    {
        uint32_t S = lay_spec_rows;
        uint32_t bw = (C - 2u - 7u) / 8u;         //ширина полосы, 1 ячейка между
        if (bw < 2u) bw = 2u;
        for (k = 0; k < 8; k++)
        {
            uint32_t lvl = viz_band[k] * (S * 4u) / 24u;
            if (lvl > S * 4u) lvl = S * 4u;
            if (lvl > viz_spec_peak[k]) viz_spec_peak[k] = lvl;
            else if (viz_spec_peak[k] >= 2u) viz_spec_peak[k] -= 2u;
        }
        for (r = 0; r < S; r++)
        {
            uint32_t base = (S - 1u - r) * 4u;    //Низ ячейки в субуровнях
            vo_cup((int32_t)(lay_spec_top + r) + 1, 1);
            //Градиент по высоте: Верх белый, середина голубая, низ синий -
            //ярче там, где энергия выше (r = 0 — верхняя строка)
            vo_color(r < S / 3u ? "37m" :
                     (r < (2u * S) / 3u ? "36m" : "34m"));
            for (k = 0; k < 8; k++)
            {
                uint32_t lvl = viz_band[k] * (S * 4u) / 24u;
                if (lvl > S * 4u) lvl = S * 4u;
                for (i = 0; i < bw; i++)
                {
                    uint32_t rem = (lvl > base) ? lvl - base : 0;
                    vo_cp(rem >= 4u ? 0x2588 :
                          rem == 3u ? 0x2593 :
                          rem == 2u ? 0x2592 :
                          rem == 1u ? 0x2591 : ' ');
                }
                vo_cp(' ');
            }
            vo_el();
        }
        //Пик-маркеры ▀ (белые) над текущим уровнем полосы
        for (k = 0; k < 8; k++)
        {
            uint32_t pk = viz_spec_peak[k];
            if (!pk) continue;
            {
                uint32_t pr = S - 1u - (pk - 1u) / 4u;
                uint32_t base = (S - 1u - pr) * 4u;
                uint32_t lvl = viz_band[k] * (S * 4u) / 24u;
                if (lvl > S * 4u) lvl = S * 4u;
                if (pr < S && lvl < base + 4u)      //не поверх полного блока
                {
                    vo_cup((int32_t)(lay_spec_top + pr) + 1,
                           (int32_t)(1u + k * (bw + 1u)));
                    vo_color("31m"); vo_cp(0x2580);   //красный маркер
                }
            }
        }
    }


    //======== Футер: Подсказки или транзитное сообщение ========
    vo_cup((int32_t)lay_footer + 1, 1);
    if (viz_msg_left)
    {
        vo_color("31m"); vo_s(" modplay: "); vo_s(viz_msg);
        viz_msg_left--;
    }
    else if (C >= 94u)
    {
        vo_color("37m"); vo_s("ESC/Q/Ctrl+C");
        vo_color("34m"); vo_s(" выход \xC2\xB7 ");
        vo_color("37m"); vo_s("SPACE");
        vo_color("34m"); vo_s(" пауза \xC2\xB7 ");
        vo_color("37m"); vo_s("L");
        vo_color("34m"); vo_s(" цикл \xC2\xB7 ");
        vo_color("37m"); vo_s("+/-");
        vo_color("34m"); vo_s(" громкость \xC2\xB7 ");
        vo_color("37m"); vo_s("[ ]");
        vo_color("34m"); vo_s(" трек \xC2\xB7 ");
        vo_color("37m"); vo_s("\xD1\x81\xD1\x82\xD1\x80\xD0\xB5\xD0\xBB\xD0\xBA\xD0\xB8/Enter");
        vo_color("34m"); vo_s(" плейлист");
    }
    else if (C >= 76u)
    {
        vo_color("37m"); vo_s("ESC/Q");
        vo_color("34m"); vo_s(" выход \xC2\xB7 ");
        vo_color("37m"); vo_s("SPACE");
        vo_color("34m"); vo_s(" пауза \xC2\xB7 ");
        vo_color("37m"); vo_s("[ ]");
        vo_color("34m"); vo_s(" трек \xC2\xB7 ");
        vo_color("37m"); vo_s("\xD1\x81\xD1\x82\xD1\x80\xD0\xB5\xD0\xBB\xD0\xBA\xD0\xB8/Enter");
        vo_color("34m"); vo_s(" плейлист");
    }
    else if (C >= 62u)
    {
        vo_color("37m"); vo_s("ESC/Q/Ctrl+C");
        vo_color("34m"); vo_s(" выход \xC2\xB7 ");
        vo_color("37m"); vo_s("SPACE");
        vo_color("34m"); vo_s(" пауза \xC2\xB7 ");
        vo_color("37m"); vo_s("L");
        vo_color("34m"); vo_s(" цикл \xC2\xB7 ");
        vo_color("37m"); vo_s("+/-");
        vo_color("34m"); vo_s(" громкость");
    }
    else if (C >= 48u)
    {
        vo_color("34m"); vo_s("ESC/Q/Ctrl+C выход \xC2\xB7 SPACE пауза \xC2\xB7 +/- громк.");
    }
    else
    {
        vo_color("34m"); vo_s("ESC/Q/Ctrl+C - выход");
    }
    vo_el();

    viz_flush_diff();
}

//Выход из полноэкранного режима:
//Сброс атрибутов, затем очистка без активного фона
static void viz_finish(void)
{
    if (viz_on)
    {
        viz_write("\x1b[0m\x1b[2J\x1b[H", 11);
        viz_on = 0;
    }
    viz_msg_left = 0;
    if (viz_cells) { mp_free(viz_cells); viz_cells = 0; }
    if (viz_prev) { mp_free(viz_prev); viz_prev = 0; }
    viz_alloc_cols = 0;
    viz_alloc_rows = 0;
}

//Запуск полноэкранного режима:
//Заливка черным, геометрия терминала, расчет раскладки.
//Если экран меньше 44x14 — остаемся в текстовом режиме.
static void viz_setup(void)
{
    //Страховка: Раскладка привязана к числу каналов модуля
    if (!song.n_ch) return;
    mp_get_geometry(&viz_cols, &viz_rows);
    if (viz_cols < 44 || viz_rows < 14)
    {
        //Не влезает — включаем текстовый режим, подсказки идут в обычный вывод
        tprintf("modplay: Проигрывание (ESC/Ctrl+C выход, space пауза, +/- громкость, [ ] трек)\n");
        return;
    }

    //---- Раскладка: Секции сверху вниз, зазоры по 1-2 строки ----
    {
        int32_t budget, spec, scope, patt, gaps, left;
        int32_t g1, g2, g3, g4;

        lay_ch_per_line = viz_cols / 26u;
        if (lay_ch_per_line < 1u) lay_ch_per_line = 1u;
        if (lay_ch_per_line > song.n_ch) lay_ch_per_line = song.n_ch;
        lay_ch_rows = (song.n_ch + lay_ch_per_line - 1u) / lay_ch_per_line;
        lay_ch_bar = viz_cols / lay_ch_per_line - 12u;
        if (lay_ch_bar < 8u) lay_ch_bar = 8u;
        if (lay_ch_bar > 48u) lay_ch_bar = 48u;
        lay_patt_ch = (viz_cols - 6u) / 7u;
        if (lay_patt_ch > song.n_ch) lay_patt_ch = song.n_ch;
        if (lay_patt_ch < 1u) lay_patt_ch = 1u;

        //Панель плейлиста:
        //Правая часть верхней половины экрана.
        //Ширина 16..46 ячеек; VU-каналы и просмотр паттерна прижимаются влево так,
        //чтобы не заходить под панель
        lay_pl_x = 0; lay_pl_w = 0; lay_pl_rows = 0;
        if (pl_count)
        {
            uint32_t pw = viz_cols - 34u;
            if (pw > 46u) pw = 46u;
            if (pw >= 16u)
            {
                lay_pl_x = viz_cols - pw - 1u;
                lay_pl_w = pw;
                while (lay_ch_per_line > 1u &&
                       lay_ch_per_line * (lay_ch_bar + 12u) > lay_pl_x)
                    lay_ch_per_line--;
                {
                    uint32_t cap = (lay_pl_x / lay_ch_per_line) - 12u;
                    if (cap < lay_ch_bar) lay_ch_bar = cap;
                    if (lay_ch_bar < 8u) lay_ch_bar = 8u;
                }
                lay_ch_rows = (song.n_ch + lay_ch_per_line - 1u) / lay_ch_per_line;
                if (lay_pl_x >= 10u)
                {
                    uint32_t maxc = (lay_pl_x - 5u) / 7u;
                    if (maxc < 1u) maxc = 1u;
                    if (lay_patt_ch > maxc) lay_patt_ch = maxc;
                }
            }
        }

        budget = (int32_t)viz_rows - 2 - (int32_t)lay_ch_rows - 1;
        spec  = budget * 15 / 100;
        scope = budget * 28 / 100;
        if (spec  < 2)  spec = 2;
        if (spec  > 14) spec = 14;
        if (scope < 2)  scope = 2;
        if (scope > 22) scope = 22;
        gaps = (budget >= spec + scope + 8) ? 4 : 0;
        patt = budget - spec - scope - gaps;
        if (patt < 3)
        {
            //Тесно, снимаем зазоры, потом режем scope/spec до минимума
            int32_t sh = 3 - patt;
            if (gaps) { int32_t cut = gaps < sh ? gaps : sh; gaps -= cut; sh -= cut; }
            if (sh > 0 && scope > 2)
                { int32_t cut = scope - 2 < sh ? scope - 2 : sh; scope -= cut; sh -= cut; }
            if (sh > 0 && spec > 2)
                { int32_t cut = spec - 2 < sh ? spec - 2 : sh; spec -= cut; sh -= cut; }
            patt = budget - spec - scope - gaps;
            if (patt < 0) patt = 0;
        }
        if (patt > 30) patt = 30;
        left = budget - spec - scope - patt - gaps;
        if (left > 0) { int32_t add = left < 4 ? left : 4; gaps += add; left -= add; }
        if (left > 0 && scope < 26)
            { int32_t room = 26 - scope; int32_t add = room < left ? room : left; scope += add; left -= add; }
        if (left > 0 && spec < 16)
            { int32_t room = 16 - spec; int32_t add = room < left ? room : left; spec += add; left -= add; }
        //остаток left — воздух перед футером (секция спектра не тянется)

        g1 = gaps / 4; g2 = gaps / 4; g3 = gaps / 4;
        g4 = gaps - 3 * (gaps / 4);

        lay_patt_rows = (uint32_t)patt;
        lay_scope_rows = (uint32_t)scope;
        lay_spec_rows = (uint32_t)spec;
        lay_ch_top = 2u + (uint32_t)g1;
        lay_patt_top = lay_ch_top + lay_ch_rows + (uint32_t)g2;
        //Без паттерна patt_rows = 0: между секциями остаются g2 + g3
        lay_scope_top = lay_patt_top + lay_patt_rows + (uint32_t)g3;
        lay_spec_top = lay_scope_top + lay_scope_rows + (uint32_t)g4;
        lay_footer = viz_rows - 1u;
    }
    if (lay_spec_top + lay_spec_rows > lay_footer) return;   //страховка

    //Строки панели:
    //От 2 до начала осциллографа; слишком узкая полоса — панель скрываем
    //(меньше 4 строк список читать нельзя)
    if (lay_pl_w)
    {
        if (lay_scope_top >= 6u) lay_pl_rows = lay_scope_top - 2u;
        if (lay_pl_rows < 4u) { lay_pl_rows = 0; lay_pl_w = 0; }
    }

    //---- Сетка ячеек для дифференциальной перерисовки ----
    //Если геометрия не менялась — используем существующие буферы,
    //но сбрасываем предыдущий кадр: Экран сейчас будет очищен.
    if (viz_cells && viz_prev &&
        viz_alloc_cols == viz_cols && viz_alloc_rows == viz_rows)
    {
        uint32_t n = viz_cols * viz_rows, i;
        for (i = 0; i < n; i++)
        {
            viz_prev[i].cp = ' ';
            viz_prev[i].col = VIZ_COL_SPACE;
        }
    }
    else
    {
        uint32_t n = viz_cols * viz_rows;

        if (viz_cells) { mp_free(viz_cells); viz_cells = 0; }
        if (viz_prev) { mp_free(viz_prev); viz_prev = 0; }

        viz_cells = (viz_cell_t *)mp_malloc(n * sizeof(viz_cell_t));
        viz_prev = (viz_cell_t *)mp_malloc(n * sizeof(viz_cell_t));
        if (!viz_cells || !viz_prev)
        {
            if (viz_cells) { mp_free(viz_cells); viz_cells = 0; }
            if (viz_prev) { mp_free(viz_prev); viz_prev = 0; }
            viz_alloc_cols = 0;
            viz_alloc_rows = 0;
            viz_on = 0;
            tprintf("modplay: нет памяти для визуализации\n");
            return;
        }
        viz_alloc_cols = viz_cols;
        viz_alloc_rows = viz_rows;
        {
            uint32_t n = viz_cols * viz_rows, i;
            for (i = 0; i < n; i++)
            {
                viz_prev[i].cp = ' ';
                viz_prev[i].col = VIZ_COL_SPACE;
            }
        }
    }

    //---- Экран: Черный фон до очистки, курсор в угол ----
    viz_write("\x1b[40m\x1b[2J\x1b[H", 12);

    s_zero8((void *)viz_peak, sizeof(viz_peak));
    s_zero8((void *)viz_note, sizeof(viz_note));
    s_zero8((void *)viz_inst, sizeof(viz_inst));
    s_zero8((void *)viz_band, sizeof(viz_band));
    s_zero8((void *)viz_spec_peak, sizeof(viz_spec_peak));
    viz_buf_head = 0;
    viz_agc = 1;
    scope_agc = 1024;
    viz_msg_left = 0;
    viz_on = 1;
    draw_viz();                       //Мгновенный первый кадр (данные нулевые)
}

//Сброс визуализационного состояния при смене трека + мгновенный кадр
static void viz_track_reset(void)
{
    s_zero8((void *)viz_peak, sizeof(viz_peak));
    s_zero8((void *)viz_note, sizeof(viz_note));
    s_zero8((void *)viz_inst, sizeof(viz_inst));
    s_zero8((void *)viz_band, sizeof(viz_band));
    s_zero8((void *)viz_spec_peak, sizeof(viz_spec_peak));
    viz_buf_head = 0;
    viz_agc = 1;
    scope_agc = 1024;
    viz_mixed_frames = 0;
    viz_msg_left = 0;
    if (viz_on) draw_viz();
}

//Раскладка панорамы:
//4 канала — амиговская 0,3 влево / 1,2 вправо, остальные — линейное распределение
static void player_init(void)
{
    uint32_t i;

    //Дефолты ProTracker на старте каждого трека:
    //speed=6, tempo=125
    speed = 6;
    tempo = 125;

    //Шаг Q16 для периода 1: (8363*428)*2^16 / rate
    base_q16 = udiv64((uint64_t)C5_BASE << 16, out_rate);
    frames_per_tick = (out_rate * 5u + tempo) / (tempo * 2u);  //rate*5/(BPM*2)
    if (!frames_per_tick) frames_per_tick = 1;

    //Рампа громкости (антиклик): ~2 мс, минимум 24 кадра
    ramp_frames = out_rate / 500u;
    if (ramp_frames < 24u) ramp_frames = 24u;
    ramp_step = (16384u + ramp_frames - 1u) / ramp_frames;

    //Коэффициенты RC-звеньев фильтра: k = 1 - exp(-2*pi*fc/fs), Q8
    flt_k_static_q8 = flt_coeff_q8(FLT_W_STATIC);
    flt_k_led_q8    = flt_coeff_q8(FLT_W_LED);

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
    song_fading = 0;
}


//  Плейлист: Сборка из аргументов командной строки и каталогов

static void pl_add(const char *path)
{
    uint32_t i, n;
    char *p;
    if (pl_count >= PL_MAX) { pl_msg_full = 1; return; }
    for (i = 0; i < pl_count; i++)              //без повторов
        if (s_eq(pl_path[i], path)) return;
    n = s_len(path);
    p = (char *)mp_malloc(n + 1);
    if (!p) return;
    for (i = 0; i <= n; i++) p[i] = path[i];
    pl_path[pl_count++] = p;
}

//Каталог:
//Имена первого уровня (с -r — вглубь, до PL_DIR_MAX_DEPTH).
//Записи сортируются по имени, скрытые (".*") пропускаются;
//Каталоги просматриваются в общем алфавитном порядке
static void pl_add_dir(const char *dir, int depth)
{
    mp_dir_t *d = mp_opendir(dir);
    char *names[128];
    uint32_t nn = 0, i, j;

    if (!d) return;
    if (s_len(dir) + 260 > PL_PATH_MAX) { mp_closedir(d); return; }

    //Первый проход - собрать имена
    for (;;)
    {
        const char *nm = mp_readdir(d);
        char *copy;
        if (!nm) break;
        if (nm[0] == '.') continue;                       //скрытые и точки
        if (nn >= 128) break;
        copy = (char *)mp_malloc(s_len(nm) + 1);
        if (!copy) break;
        for (i = 0; (copy[i] = nm[i]) != '\0'; i++) { }
        names[nn++] = copy;
    }
    mp_closedir(d);

    //Сортировка имен вставками (регистр не важен)
    for (i = 1; i < nn; i++)
    {
        char *x = names[i];
        j = i;
        while (j > 0 && s_cicmp(names[j - 1], x) > 0)
        {
            names[j] = names[j - 1];
            j--;
        }
        names[j] = x;
    }

    //Второй проход: .mod-файлы в плейлист, каталоги — рекурсия
    for (i = 0; i < nn; i++)
    {
        char full[PL_PATH_MAX];
        const char *nm = names[i];
        j = 0;
        while (dir[j] && j < PL_PATH_MAX - 1) { full[j] = dir[j]; j++; }
        if (j && full[j - 1] != '/' && full[j - 1] != '\\' &&
            j < PL_PATH_MAX - 1)
            full[j++] = '/';
        {
            uint32_t k = 0;
            while (nm[k] && j < PL_PATH_MAX - 1) full[j++] = nm[k++];
        }
        full[j] = '\0';
        if (mp_is_dir(full) == 1)
        {
            if (opt_recursive && depth < PL_DIR_MAX_DEPTH)
                pl_add_dir(full, depth + 1);
        }
        else if (s_is_mod_name(nm))
        {
            pl_add(full);
        }
        mp_free(names[i]);
    }
}

static void pl_build(const char **inputs, uint32_t n_inputs)
{
    uint32_t i;
    for (i = 0; i < n_inputs; i++)
    {
        if (mp_is_dir(inputs[i]) == 1) pl_add_dir(inputs[i], 0);
        else pl_add(inputs[i]);
    }
}

//Число строк списка в панели (без шапки)
static uint32_t pl_visible_rows(void)
{
    return (lay_pl_rows > 1u) ? lay_pl_rows - 1u : 0u;
}

//Сдвиг окна прокрутки так, чтобы idx был виден
static void pl_scroll_to(uint32_t idx)
{
    uint32_t vis = pl_visible_rows();
    if (!vis || pl_count <= vis) { pl_top = 0; return; }
    if (idx < pl_top) pl_top = idx;
    else if (idx - pl_top >= vis) pl_top = idx - vis + 1u;
}

//  Смена трека

//0 = успех; -1 = файл не читается или не MOD (плейлист идет дальше)
static int load_track(uint32_t idx)
{
    uint8_t *nb;
    uint32_t nsz = 0;

    nb = mp_load_file(pl_path[idx], &nsz);
    if (!nb)
    {
        tprintf("modplay: Не удалось загрузить %s\n", s_basename(pl_path[idx]));
        return -1;
    }
    if (mod_load(nb, nsz, &song) != 0)
    {
        mp_free(nb);
        tprintf("modplay: Невалидный MOD-файл: %s\n", s_basename(pl_path[idx]));
        return -1;
    }
    if (modbuf) mp_free(modbuf);
    modbuf = nb;
    modbuf_size = nsz;
    return 0;
}

//  Клавиши (общая для всех платформ обработка)

static void core_poll_keys(void)
{
    for (;;)
    {
        int k = mp_read_key();
        if (k == MPK_NONE) break;
        switch (k)
        {
        case MPK_ESC:
        case MPK_CTRL_C:
        case 'q':
        case 'Q':
            quit_req = 1;
            song_ended = 1;
            opt_loop = 0;
            return;
        case ' ':
        case 'p':
        case 'P':
            paused = paused ? 0u : 1u;
            if (viz_on)
            {
                viz_msg_set(paused ? "Пауза" : "Продолжить");
                draw_viz();       //Индикатор PAUSE рисуем сразу, не через 100 мс
            }
            else tprintf("modplay: %s\n", paused ? "Пауза" : "Продолжить");
            break;
        case 'l':
        case 'L':
            opt_loop = opt_loop ? 0u : 1u;
            if (viz_on) viz_msg_set(opt_loop ? "Цикл вкл" : "Цикл выкл");
            else tprintf("modplay: Цикл %s\n", opt_loop ? "Вкл" : "Выкл");
            break;
        case 'f':
        case 'F':
            flt_master = flt_master ? 0u : 1u;
            if (viz_on) viz_msg_set(flt_master ? "Фильтр вкл" : "Фильтр выкл");
            else tprintf("modplay: Фильтр %s\n", flt_master ? "Вкл" : "Выкл");
            break;
        case '-':
        case '_':
            if (master_q8 > 64) master_q8 -= 32;
            if (viz_on) viz_msg_vol();
            else tprintf("modplay: Громкость %u процентов\n", master_q8 * 100u / 256u);
            break;
        case '+':
        case '=':
            if (master_q8 < 512) master_q8 += 32;
            if (viz_on) viz_msg_vol();
            else tprintf("modplay: Громкость %u процентов\n", master_q8 * 100u / 256u);
            break;
        case '[':                 //Предыдущий трек плейлиста
            pl_action = PL_ACT_PREV;
            song_ended = 1;
            paused = 0;
            return;               //Не чистим дальше: Повторные нажатия должны сработать на следующем треке
        case ']':
            pl_action = PL_ACT_NEXT;
            song_ended = 1;
            paused = 0;
            return;
        case MPK_UP:              //Выбор в панели — только при визуализации
            if (viz_on && lay_pl_w && pl_sel > 0)
            {
                pl_sel--;
                pl_scroll_to(pl_sel);
            }
            break;
        case MPK_DOWN:
            if (viz_on && lay_pl_w && pl_sel + 1u < pl_count)
            {
                pl_sel++;
                pl_scroll_to(pl_sel);
            }
            break;
        case MPK_ENTER:           //Играть выбранный (рестарт, если тот же)
            if (viz_on && lay_pl_w && pl_count)
            {
                pl_action = PL_ACT_SELECT;
                song_ended = 1;
                paused = 0;
                return;
            }
            break;
        default:
            break;
        }
    }
}

//  Главный цикл воспроизведения

static int run_playback(void)
{
    //Кусок 256 кадров: стерео 1024 байта, моно 512
    static int16_t bounce[256 * 2];
    const uint32_t chunk_frames = 256;
    uint32_t fbytes = out_ch * 2u;
    uint32_t fed = 0;
    uint32_t preload = mp_audio_buf_bytes() * 2u;
    uint32_t next_report = out_rate;      //Отчет раз в секунду (в кадрах)
    uint32_t next_viz = 0;                //Кадр визуализации раз в ~100 мс
    uint32_t mixed_total = 0;
    int started = 0;

    while (!song_ended)
    {
        uint32_t n, bytes;

        if (paused)
        {
            //Пауза:
            //Микшер заморожен, в кольцо льется тишина, чтобы DMA не опустошился
            //(позиции не сбрасываются — в отличие от стопа)
            s_zero8((void *)bounce, chunk_frames * fbytes);
            if (mp_audio_play((const void *)bounce, chunk_frames * fbytes) != 0)
            {
                viz_finish();       //Вернуть обои даже при аварийном выходе
                return -1;
            }
            core_poll_keys();
            mp_yield();
            continue;
        }

        n = mix_frames(bounce, chunk_frames);
        bytes = n * fbytes;
        if (mp_audio_play((const void *)bounce, bytes) != 0)
        {
            viz_finish();           //Вернуть обои даже при аварийном выходе
            tprintf("modplay: audio_play вернул ошибку\n");
            return -1;
        }
        fed += bytes;
        mixed_total += n;
        viz_mixed_frames = mixed_total;

        if (!started && fed >= preload)
        {
            mp_audio_start();
            started = 1;
        }

        core_poll_keys();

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
            tprintf("modplay: ord %u/%u row %u  %u pct\n",
                    order + 1u, song.n_orders, row,
                    (done_rows * 100u) / (total_rows ? total_rows : 1u));
            next_report += out_rate;
        }
    }
    viz_msg_left = 0;
    return 0;
}

//  Справка

static void print_help(void)
{
    tputs(
"modplay - проигрыватель ProTracker MOD (SefetOS / POSIX / Windows)\n"
"\n"
"использование:\n"
"  modplay [опции] файл.mod [файл2.mod ... | каталог ...]\n"
"\n"
"опции:\n"
"  -noviz      играть без полноэкранной визуализации (только текстовый\n"
"              вывод через printf, экран не очищается)\n"
"  -r          просматривать каталоги рекурсивно (по умолчанию один\n"
"              уровень)\n"
"  -loop, -l   зациклить текущий трек\n"
"  -info       показать информацию о модуле и выйти\n"
"  -vol N      громкость 25..200 (по умолчанию 100)\n"
"  -rate N     частота вывода 8000..48000 (по умолчанию 44100)\n"
"  -nofilter   выключить фильтр Amiga (по умолчанию включен; F в игре\n"
"              переключает, E0x в модуле управляет LED-каскадом)\n"
"  -wav FILE   (host-сборка) писать вывод в WAV-файл FILE\n"
"  -fast       (host-сборка) рендер без выдерживания реального времени\n"
"  --help, -h  эта справка\n"
"\n"
"плейлист:\n"
"  все файлы из командной строки; каталог в командной строке добавляет\n"
"  свои .mod-файлы (первый уровень, с -r - рекурсивно). Клавиши [ и ] -\n"
"  предыдущий/следующий трек, работают и в -noviz. В режиме визуализации\n"
"  плейлист рисуется в правой части верхней половины экрана: стрелки\n"
"  вверх/вниз двигают выбор, Enter играет выбранный.\n"
"\n"
"клавиши:\n"
"  ESC / Q / Ctrl+C  выход        SPACE / P  пауза\n"
"  L   цикл трека                 F          фильтр Amiga\n"
"  + / -      громкость\n"
"  [   предыдущий трек            ]          следующий трек\n"
"  (стрелки и Enter - только при включенной визуализации)\n");
}

static void print_usage_short(void)
{
    tprintf("Использование: modplay [-noviz] [-r] [-loop] [-info] [-vol N] [-rate N]"
            " [-nofilter] [-wav FILE] [--help] file.mod | dir ...\n");
}

//  Точка входа (main() платформенного модуля вызывает mp_main)

int mp_main(int argc, char *argv[])
{
    const char *inputs[64];
    uint32_t n_inputs = 0;
    const char *opt_wav_path = 0;
    uint32_t opt_rate = 44100;
    mp_audio_fmt_t fmt;
    int i;

    for (i = 1; i < argc; i++)
    {
        const char *a = argv[i];
        if (s_eq(a, "--help") || s_eq(a, "-h") || s_eq(a, "-help") ||
            s_eq(a, "/?"))
        {
            print_help();
            return 0;
        }
        else if (s_eq(a, "-loop") || s_eq(a, "-l")) opt_loop = 1;
        else if (s_eq(a, "-info")) opt_info = 1;
        else if (s_eq(a, "-noviz")) opt_noviz = 1;
        else if (s_eq(a, "-nofilter")) flt_master = 0;
        else if (s_eq(a, "-r")) opt_recursive = 1;
        else if (s_eq(a, "-fast")) mp_audio_set_fast();
        else if (s_eq(a, "-wav") && i + 1 < argc) opt_wav_path = argv[++i];
        else if (s_eq(a, "-vol") && i + 1 < argc)
        {
            int ok;
            uint32_t v = parse_dec(argv[++i], &ok);
            if (ok) master_q8 = (uint32_t)clampi((int32_t)(v * 256u / 100u), 25, 512);
        }
        else if (s_eq(a, "-rate") && i + 1 < argc)
        {
            int ok;
            uint32_t v = parse_dec(argv[++i], &ok);
            if (ok && v >= 8000 && v <= 48000) opt_rate = v;
        }
        else if (a[0] == '-' && a[1] != '\0')
        {
            tprintf("modplay: Неизвестный аргумент %s\n", a);
            print_usage_short();
            return 1;
        }
        else if (n_inputs < 64) inputs[n_inputs++] = a;
    }

    if (!n_inputs)
    {
        print_usage_short();
        tprintf("try: modplay --help\n");
        return 1;
    }

    if (opt_wav_path) mp_audio_set_wav(opt_wav_path);

    //Плейлист: Файлы и каталоги из командной строки
    pl_build(inputs, n_inputs);
    if (!pl_count)
    {
        tprintf("modplay: Не найдено подходящих файлов\n");
        return 1;
    }
    if (pl_msg_full)
        tprintf("modplay: Плейлист полон, только %u треков\n", (uint32_t)PL_MAX);

    mp_platform_init();

    if (opt_info)
    {
        uint32_t found = 0;
        for (i = 0; (uint32_t)i < pl_count; i++)
        {
            if (load_track((uint32_t)i) != 0) continue;
            if (found) tputs("\n");
            mod_print_info();
            found++;
        }
        if (modbuf) { mp_free(modbuf); modbuf = 0; }
        mp_platform_shutdown();
        if (!found) { tprintf("modplay: Нет валидных MOD-файлов\n"); return 1; }
        return 0;
    }

    if (mp_audio_init() != 0)
    {
        tprintf("modplay: Нет аудио драйвера\n");
        mp_platform_shutdown();
        return 1;
    }
    if (mp_audio_configure(opt_rate, &fmt) != 0)
    {
        tprintf("modplay: Конфигурирование аудио не удалось\n");
        mp_audio_finish();
        mp_platform_shutdown();
        return 1;
    }
    out_rate = fmt.rate;
    out_ch = fmt.channels;

    uint8_t viz_started = 0;

    for (;;)
    {
        if (load_track(pl_cur) != 0)
        {
            //Трек не читается — пропускаем, пока что-то не загрузится
            pl_cur++;
            if (pl_cur >= pl_count) break;
            pl_sel = pl_cur;
            pl_scroll_to(pl_sel);
            continue;
        }

        //Заливка экрана один раз на всю сессию — после первой загрузки:
        //Раскладка зависит от song.n_ch (число каналов модуля)
        if (!opt_noviz && !viz_started) { viz_setup(); viz_started = 1; }

        player_init();
        viz_track_reset();
        paused = 0;

        if (opt_noviz)
            tprintf("modplay: Трек %u/%u: %s (скорость %u, темп %u бзм)\n",
                    pl_cur + 1u, pl_count, s_basename(pl_path[pl_cur]),
                    speed, tempo);
        else if (pl_count > 1u)
            viz_msg_set(s_basename(pl_path[pl_cur]));

        if (run_playback() != 0) break;    //фатальная ошибка аудио

        if (quit_req) break;               //ESC/Q/Ctrl+C — конец всему

        //Переход: [ / Enter / следующий по списку
        if (pl_action == PL_ACT_PREV)
            pl_cur = (pl_cur + pl_count - 1u) % pl_count;
        else if (pl_action == PL_ACT_SELECT)
            pl_cur = (pl_sel < pl_count) ? pl_sel : 0u;
        else
        {
            pl_cur++;                      //']' или естественный конец трека
            if (pl_cur >= pl_count) break; //за последним треком плейлист кончается
        }
        pl_action = PL_ACT_NONE;
        pl_sel = pl_cur;
        pl_scroll_to(pl_cur);
        mp_audio_drain();                  //хвост предыдущего трека доиграть
    }

    viz_finish();
    if (modbuf) { mp_free(modbuf); modbuf = 0; }
    mp_audio_finish();
    mp_platform_shutdown();
    tprintf("modplay: Готово\n");
    return 0;
}
