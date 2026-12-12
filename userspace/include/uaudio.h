/*
 * Copyright (C) 2012-2026 SEFETOS by Dmitry H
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

#ifndef UAUDIO_H
#define UAUDIO_H

//uaudio.h — единый пользовательский ABI звуковых драйверов (Ring 3) и API общей
//аудио-библиотеки (userspace/lib/uaudio.c).
//
//Заголовок общий для драйверов и Ring 3-клиентов, чтобы раскладка
//оп-кодов и shared-структуры совпадали у обеих сторон.
//Подключается и драйверами (drivers/ac97_driver/ac97_driver.c, будущий sb16), и
//программами (userspace/examples/beep, userspace/examples/sine).
//
//Схема работы Ring 3 со звуком (см. drv_format.h, drv_user_api_t):
//  1. h = drv_open("sound") — активный звуковой драйвер; sound_layer.c
//     публикует его под алиасом "sound". Можно открыть и по имени железа
//     ("ac97", "sb16", ...) — тогда программа получит конкретный контроллер, а не
//     активный по priority.
//  2. drv_ioctl(h, DRV_IOCTL_GET_SHARED, &map) — отобразить shared-блок (control-блок
       //snd_uctl_t + кольцевой буфер семплов) в свою память.
//  3. Дальше программа пишет семплы в кольцо и двигает ctl->sw_pos сама,
//     а драйвер по таймеру (IRQ0) двигает ctl->hw_pos и подкармливает контроллер
//  4. Управление (старт/стоп/параметры/громкость) — универсальные оп-коды SND_UOP_*;
//     набор одинаков у всех звуковых драйверов, поэтому программа не знает, какое железо под ней.
//
//Разделение op-кодов:
//  0x000..0x0FF — менеджер драйверов (DRV_IOCTL_GET_INFO / GET_SHARED);
//  0x100..0x10F — универсальные звуковые операции SND_UOP_* (обязательны к поддержке каждым
//  DESCR_SOUND_DRIVER);
//  0x110 и выше — приватные op-коды конкретного драйвера (AC97_OP_GET_INFO — карточка кодека,
//  см. ac97_user.h).

#include <stdint.h>
#include <stddef.h>
#include "syscall.h"
#include "../../drivers/include_drivers/drv_format.h"
#include "../../drivers/include_drivers/driver_sound_layer.h"

//---------------- имя алиаса активного звукового драйвера ----------------
//(SND_ACTIVE_NAME определён в driver_sound_layer.h = "sound":
//sound_layer.c публикует активный драйвер в реестре менеджера под этим именем.
//Выбирать конкретное железо по имени тоже можно — "ac97", "sb16", ...)

//---------------- универсальные оп-коды SYS_DRV_IOCTL (0x100..0x10F) -----
#define SND_UOP_GET_INFO    0x101  //arg = snd_uctl_t* (out): снимок ctl-блока
#define SND_UOP_GET_HW      0x102  //arg = snd_pcm_hw_info_t* (out): возможности
#define SND_UOP_SET_PARAMS  0x103  //arg = snd_uparams_t* (только в STOPPED)
#define SND_UOP_PREPARE     0x104  //arg = NULL
#define SND_UOP_START       0x105  //arg = NULL
#define SND_UOP_STOP        0x106  //arg = NULL
#define SND_UOP_SET_VOLUME  0x107  //arg = snd_uvolume_t*
#define SND_UOP_GET_VOLUME  0x108  //arg = snd_uvolume_t* (in: channel; out: left/right)
#define SND_UOP_SET_MUTE    0x109  //arg = snd_umute_t*
#define SND_UOP_GET_MUTE    0x10A  //arg = snd_umute_t* (in: channel; out: mute)
//0x10B зарезервирован под SND_UOP_WRITE (PIO-драйверы без DMA-кольца);
//в v1 не используется: библиотека работает только с DMA-кольцом (ring_bytes > 0)

//---------------- состояния потока (snd_uctl_t.state) ---------------------
#define SND_UST_STOPPED     0
#define SND_UST_RUNNING     1

//---------------- карточка shared-памяти ----------------------------------
//Раскладка блока, отдаваемого через DRV_IOCTL_GET_SHARED, едина для всех
//звуковых драйверов:
//
//  offset 0x000 - control-страница: snd_uctl_t (+ BDL контроллера,
//     если он есть — с фиксированного смещения драйвера);
//     Ring 3 не должен писать в control-страницу, кроме полей sw_pos (и чтения остальных)
//  offset ring_off - кольцевой буфер семплов (nbufs * buf_bytes байт)
//
//Кольцо — это аппаратные буферы контроллера (AC97: слоты BDL):
//i-й буфер железа лежит в кольце по смещению i*buf_bytes,
//физических копий данных нет. Позиции sw_pos/hw_pos — монотонные счетчики байт от начала потока
//(не индексы кольца);
//Позиция в кольце = pos % ring_bytes.
//Арифметика разностей беззнаковая — устойчива к переполнению 32 бит (~6 часов непрерывного
//стерео-потока 48 кГц).
//
//Порядок обновления: producer (Ring 3) сначала пишет семплы, потом увеличивает ctl->sw_pos;
//Потребитель (драйвер по таймеру) сначала читает sw_pos, потом двигает hw_pos.
//Оба — 32-битные выровненные volatile-записи.
//Расшаренная память отображается uncached (DRV_SHARED_UC) — видима устройству сразу.

#define SND_UCTL_ABI        1
#define SND_UCTL_MAGIC      0x31444E53u   // "SND1" LE

typedef struct snd_uctl
{
    uint32_t magic;               //SND_UCTL_MAGIC
    uint32_t abi;                 //SND_UCTL_ABI
    uint32_t enabled;             //устройство найдено и инициализировано
    uint32_t rate;                //текущая частота дискретизации, Гц
    uint32_t channels;            //число каналов (1 моно, 2 стерео)
    uint32_t format;              //один SND_FMT_* (v1: SND_FMT_S16_LE)
    uint32_t ring_off;            //смещение кольца семплов от начала блока
    uint32_t ring_bytes;          //размер кольца, байт (nbufs * buf_bytes);
                                  //0 = DMA-кольца нет (PIO-драйвер, v1 не поддержан)
    uint32_t buf_bytes;           //размер одного аппаратного буфера, байт
    uint32_t nbufs;               //число буферов в кольце
    uint32_t features;            //SND_FEAT_* (DMA_RING/PIO/PLAYBACK/...)

    volatile uint32_t sw_pos;     //[Ring 3] записано байт (монотонно)
    volatile uint32_t hw_pos;     //[драйвер] проиграно байт (монотонно)
    volatile uint32_t state;      //SND_UST_*
    volatile uint32_t underruns;  //число опустошений кольца (DMA остановился)
    volatile uint32_t overruns;   //производитель обогнал более чем на кольцо

    uint32_t reserved[55];        //хвост control-страницы (за структурой
                                  //драйвер может держать свои служебные
                                  //блоки — BDL и т.п., см. ac97_user.h)
} snd_uctl_t;

//---------------- параметры потока ----------------------------------------
typedef struct snd_uparams
{
    uint32_t rate;                //Гц
    uint32_t channels;            //1 или 2
    uint32_t format;              //один SND_FMT_* (значение, не маска)
} snd_uparams_t;

//---------------- громкость / mute ----------------------------------------
typedef struct snd_uvolume
{
    uint32_t channel;             //SND_MIX_CH_MASTER или SND_MIX_CH_PCM
    uint8_t  left;                //0..100
    uint8_t  right;               //0..100
} snd_uvolume_t;

typedef struct snd_umute
{
    uint32_t channel;             //SND_MIX_CH_*
    int32_t  mute;                //0/1
} snd_umute_t;

//==========================================================================
//  Общая аудио-библиотека (userspace/lib/uaudio.c)
//==========================================================================
//Минимальный набор "инициализация — параметры — громкость — семплы — финализация",
//одинаковый для любого DESCR_SOUND_DRIVER.
//Ошибки — отрицательные DRV_ERR_* из drv_format.h; 0 = успех.

//Подключиться к активному звуковому драйверу (drv_open("sound"), затем
//перебор известных имен), отобразить shared-блок, проверить контракт.
//Повторный вызов после успешного — no-op. Возврат 0 или DRV_ERR_*.
int  audio_init(void);

//Финализация: стоп потока (если играл), drv_close, сброс контекста.
void audio_shutdown(void);

//Формат потока: SET_PARAMS + PREPARE.
//Только при STOPPED: если поток играет, библиотека сама остановит его.
//После успешного вызова счетчики позиций обнулены — перед START нужно залить данные заново.
//v1: формат только SND_FMT_S16_LE, каналы 1..2.
int  audio_configure(uint32_t rate, uint32_t channels, uint32_t format);

int  audio_start(void);
int  audio_stop(void);

//Неблокирующая запись в кольцо без промежуточной копии:
//возвращает до bytes байт свободного места одним или двумя кусками
//(кольцо может разорвать диапазон о конец).
//*len1/*len2 = сколько реально дали.
//Возврат 0, если дали все bytes; DRV_ERR_BUSY, если дали меньше.
int  audio_reserve(uint32_t bytes, void **ptr1, uint32_t *len1,
                   void **ptr2, uint32_t *len2);

//Зафиксировать данные: вызывать после записи в буферы из audio_reserve (сначала данные,
//потом указатель — контракт shared-кольца).
void audio_commit(uint32_t bytes);

//Блокирующе дождаться свободного места под bytes (yield между опросами).
int  audio_wait(uint32_t bytes);

//Удобная блокирующая запись:
//режет данные на куски с запасом в два буфера, копирует в кольцо, двигает sw_pos.
//Держит запас — DMA не догоняет запись вплотную и не опустошается.
int  audio_play(const void *data, uint32_t bytes);

//Дождаться, пока железо доиграет всё зафиксированное (хвост потока).
int  audio_drain(void);

//Текущая задержка воспроизведения, байт (sw_pos - hw_pos).
uint32_t audio_latency_bytes(void);

//Громкость/mute (каналы SND_MIX_CH_*, значения 0..100).
int  audio_volume(uint32_t channel, uint8_t left, uint8_t right);
int  audio_get_volume(uint32_t channel, uint8_t *left, uint8_t *right);
int  audio_mute(uint32_t channel, int mute);
int  audio_get_mute(uint32_t channel, int *mute);

//Прямой доступ (для тонких случаев): control-блок, кольцо, размер кадра.
snd_uctl_t *audio_ctl(void);
uint8_t    *audio_ring(void);
uint32_t    audio_frame_bytes(void);   //каналы * байт на сэмпл (S16_LE=2, U8/S8=1); 0 до audio_init

#endif /* UAUDIO_H */
