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

//sb16_driver.c — драйвер Sound Blaster 16 (DSP 4.x).
//
//На чём тестилось:
//  - QEMU: -device sb16 (iobase=0x220, irq=5, dma=1, dma16=5, DSP 4.5);
//  - Машина с Geode GX1: VSA (SMM-код BIOS) эмулирует SB16 — настройки задаются в BIOS Setup,
//    по умолчанию 0x220/5/1/5 (Проверено на Warcraft II).
//    Программного запроса настроек у VSA нет — их дает /config/drivers/sb16.cfg
//    (см. drv_config.h) и утилита sbconfig.
//
//Архитектура:
//  1. Грузится как обычный .drv-модуль (DRV1) из /adrv по boot.cfg:
//     отдает структурку snd_driver_t (DESCR_SOUND_DRIVER) -> sound_layer.c
//     и drv_user_api_t (ioctl + timer_poll + shared-память) -> drv_user.c.
//  2. Воспроизведение — ISA DMA (8237) в режиме auto-init:
//     контроллер сам циклически читает один непрерывный буфер-кольцо,
//     само кольцо 32 КБ, выровнено на границу 128 КБ:
//     тогда оно целиком лежит и в 64-КБ странице 8-битного
//     канала, и в 128-КБ странице 16-битного (ограничение 8237).
//     Ring 3 пишет семплы прямо в кольцо (DRV_IOCTL_GET_SHARED) и двигает ctl->sw_pos
//  3. Позиция железа (ctl->hw_pos) считается прерыванием через timer_poll (IRQ0, 100 Гц)
//     по IRQ-статусу DSP (микшер 0x82):
//     бит = "блок доставлен потребителю" = полный проход кольца;
//     Внутри прохода позиция интерполируется по тикам (темп калибруется по факту между completion'ами).
//     Параллельно читается счетчик канала 8237 как резервный признак жизни:
//     По исходникам QEMU SB_read_DMA обновляет now[COUNT] на каждый шаг потребления,
//     так что движение счетчика означает, что данные реально уходят в звук.
//     Если 0x82 молчит, а счетчик двигается — тракт жив, позиция считается по счетчику;
//     Если стоят оба — тракт мертв, timer_poll напишет диагностику "stall diag"
//     Прерывания устройства не используются:
//     в QEMU и на Geode IRQ5/7 замаскированы в PIC после pic_init (isr.c), линия простоя никому
//     не мешает, биты статуса копятся в 0x82 и ack'аются опросом
//     (0x0E/0x0F), это всё одинаково работает на QEMU, 86Box и реальном железе.
//  4. Многозадачность: ioctl — в контексте задачи (может спать через yield_ptr),
//     сериализация busy-флагом (cli test-and-set, без ожидания — второй претендент сразу
//     получает DRV_ERR_BUSY);
//     timer_poll — строго неблокирующий, гейтится состояниями STOPPED/RUNNING и не берет busy вовсе.
//
//Форматы v1: 8-бит unsigned (SND_FMT_U8, канал st.dma) и 16-бит signed
//LE (SND_FMT_S16_LE, канал st.hdma), 5000..44100 Гц, моно/стерео.

#include "../../include-kernel/bootinfo.h"
#include "../../include-kernel/ports_io.h"
#include "../../include-kernel/lib.h"
#include "../../drivers/include_drivers/drv_format.h"
#include "../../drivers/include_drivers/drv_config.h"
#include "../../drivers/include_drivers/driver_sound_layer.h"
#include "../../userspace/include/sb16_user.h"

// ---------------- параметры кольца ----------------
#define SB16_CTL_BYTES  4096        //control-страница (snd_uctl_t)
#define SB16_RING_BYTES 32768       //кольцо DMA: один проход auto-init
                                    //32 КБ = 8192 кадра S16-стерео = ~186 мс
#define SB16_NBUFS      4           //виртуальное деление кольца для
#define SB16_BUF_BYTES  (SB16_RING_BYTES / SB16_NBUFS)   //uaudio (запасы)

// ---------------- DSP (io-база) ----------------
#define SB16_DSP_RESET  0x06        //write: 1 затем 0 = reset; ответ 0xAA
#define SB16_DSP_READ   0x0A        //read data
#define SB16_DSP_WRITE  0x0C        //write command/data; bit7 статуса = занят
#define SB16_DSP_STATUS 0x0E        //bit7: данные доступны (+ACK 8-бит IRQ)
#define SB16_DSP_IRQ16  0x0F        //чтение ACK'ает 16-бит IRQ (v1 не нужно)

// ---------------- микшер ----------------
#define SB16_MIXER_ADDR 0x04
#define SB16_MIXER_DATA 0x05
#define SB16_MIX_RESET  0x00        //запись 0 = сброс микшера
#define SB16_MIX_VOICE  0x04        //PCM/DAC громкость (3 бита на канал)
#define SB16_MIX_MIC    0x0A        //микрофон (2 бита)
#define SB16_MIX_MASTER 0x22        //мастер (3 бита на канал)
//Поля инвертированы: 0 = громче всего, 7 = тише всего (аттенюатор).
//Биты: [7..5] L, [4] свободен, [3..1] R, [0] свободен.

//Нативные 5-битные регистры громкости CT1745 (шкала линейная:
//0 = тише всего, 31 = громче всего; биты [7..3], младшие не влияют).
//Именно они управляют выходом DMA-ЦАП в честных реализациях микшера
//(86Box/DOSBox), а QEMU громкость микшера не применяет вовсе.
#define SB16_MIX_MSTL5   0x30       //мастер L
#define SB16_MIX_MSTR5   0x31       //мастер R
#define SB16_MIX_VOICEL5 0x32       //ЦАП (voice) L
#define SB16_MIX_VOICER5 0x33       //ЦАП (voice) R

//Нативные регистры выбора IRQ/DMA CT1745: честные реализации микшера
//(86Box) по ним РАЗМАРШРУТИВАЮТ IRQ-линию и DMA-каналы DSP (пишут их
//внутрь DSP-структуры), QEMU эти регистры не применяет, реальная железка
//выбирает среди джамперных опций. 0x80: бит0=IRQ2, 1=IRQ5, 2=IRQ7, 3=IRQ10
//(несколько бит = несколько IRQ). 0x81: биты 0x01/0x02/0x08 = 8-битный DMA
//0/1/3, 0x20/0x40/0x80 = 16-битный DMA 5/6/7. Сбросу микшера не подчиняются.
//Нюанс 86Box: запись 0x81 СНАЧАЛА ставит 16-битный канал в 4 (каскад,
//недействителен), потом применяет биты - поэтому 16-битные биты включаем
//всегда, когда hdma задан, за один байт.
#define SB16_MIX_IRQSEL  0x80       //выбор IRQ
#define SB16_MIX_DMASEL  0x81       //выбор DMA 8/16 бит

// ---------------- DSP команды ----------------
#define SB16_CMD_RATE   0x41        //+2 байта: частота hi/lo
#define SB16_CMD_8AUTO  0xC6        //8-бит, auto-init (bit2), FIFO (bit1)
#define SB16_CMD_16AUTO 0xB6        //16-бит, auto-init, FIFO
                                    //d1: bit4 = signed, bit5 = stereo
                                    //d2,d3: размер блока (8-бит: байты-1,
                                    //16-бит: СЭМПЛОВ-1), блок = кольцо
#define SB16_CMD_SPKON  0xD1
#define SB16_CMD_SPKOFF 0xD3
#define SB16_CMD_HALT8  0xD0
#define SB16_CMD_HALT16 0xD5
#define SB16_CMD_EXIT8  0xDA        //выйти из auto-init после блока
#define SB16_CMD_EXIT16 0xD9
#define SB16_CMD_VERSION 0xE1       //ответ: major, minor
#define SB16_CMD_IRQT8  0xF2        //тест: ставит бит 8-бит IRQ в 0x82
#define SB16_CMD_IRQT16 0xF3        //тест: ставит бит 16-бит IRQ в 0x82

// ---------------- ISA DMA (8237) ----------------
#define ISA8_STATUS 0x08            //read: DREQ[7:4] + TC[3:0] ctrl 1
#define ISA8_MASK   0x0A
#define ISA8_MODE   0x0B
#define ISA8_FF     0x0C            //сброс byte flip-flop
#define ISA8_ADDR(ch) (0x00 + (ch) * 2)
#define ISA8_CNT(ch)  (0x01 + (ch) * 2)
static const uint8_t isa8_page[4] = { 0x87, 0x83, 0x81, 0x82 };

#define ISA16_STATUS 0xD0           //read: DREQ[7:4] + TC[3:0] ctrl 2
#define ISA16_MASK   0xD4
#define ISA16_MODE   0xD6
#define ISA16_FF     0xD8

#define ISA16_ADDR(ch) (0xC0 + ((ch) - 4) * 4)
#define ISA16_CNT(ch)  (0xC2 + ((ch) - 4) * 4)
static const uint8_t isa16_page[4] = { 0x8F, 0x8B, 0x89, 0x8A };

//Режим 8237: single transfer (D7-6=01), инкремент (D5=0), auto-init
//(D4=1), READ (D3-2=10: память -> устройство), канал в D1-0
#define DMA_MODE_AUTO_READ  0x58

// ---------------- прочее ----------------
#define SB16_MIN_RATE   5000        //ограничения QEMU sb16 (SAMPLE_RATE_*)
#define SB16_MAX_RATE   44100
#define SB16_DMA_NOCHAN 0xFF        //канал не задан конфигом/BIOS

//кандидаты для probe=1 (классический ISA-ряд)
static const uint16_t sb16_probe_list[] =
{
    0x220, 0x240, 0x210, 0x230, 0x250, 0x260, 0x280
};

// =====================================================================
//  Состояние
// =====================================================================

typedef struct
{
    //оборудование
    uint8_t  enabled;           //DSP найден и инициализирован
    uint8_t  diag;              //SND_DIAG_* последней неудачи
    uint32_t diag_val;
    uint32_t io;                //база DSP
    uint32_t irq;               //из конфига (v1 не используется, для докладов)
    uint8_t  dma;               //8-битный канал 0..3, SB16_DMA_NOCHAN = нет
    uint8_t  hdma;              //16-битный канал 5..7, SB16_DMA_NOCHAN = нет
    uint8_t  dsp_major, dsp_minor;
    uint8_t  probe;             //scan по sb16_probe_list при неудаче

    uint8_t  path_dead[2][2];   //[use_hdma][channels-1]

    //DMA-регион: ctl-страница + кольцо (выровненное на 128 КБ)
    uint8_t  dma_ready;
    void    *dma_va;            //virt региона (== phys: identity, uncached)
    uint32_t dma_phys;          //физический адрес начала региона
    uint32_t dma_alloc_size;    //полный размер выделения (для dma_free)
    uint32_t ring_off;          //смещение кольца от dma_va (кратно 128 КБ)

    //поток
    uint32_t rate;
    uint32_t channels;
    uint32_t format;            //SND_FMT_U8 или SND_FMT_S16_LE
    uint8_t  use_hdma;          //1 = 16-битный режим (канал hdma)

    //Учет через IRQ-статус DSP (микшер-регистр 0x82).
    //Бит ставится железом, когда блок доставлен потребителю —
    //на QEMU это "данные приняты аудио-движком", на реальном SB16 — блок передан по DMA.
    //Движение счетчика канала 8237 — резервный признак жизни тракта:
    //он меняется только при фактическом потреблении данных.
    //hw_pos = pos_base + блоки + позиция внутри прохода.
    //Это потребленная позиция потока;
    //опубликованная c->hw_pos не превышает sw_pos (перебор в пустоту Ring 3 не видит, см. timer_poll).
    volatile uint32_t hw_pos;       //потреблено байт потока (монотонно)
    volatile uint32_t blocks_done;  //завершено блоков с последнего старта тракта
    uint32_t pos_base;              //позиция потока, отвечающая началу кольца
                                    //при текущей арм-геометрии (старт/резюм)
    uint8_t  idle;                  //1 = тракт заглушен после перебора:
                                    //весь записанный материал проигран, DSP
                                    //остановлен до новых данных
    uint32_t idle_pos;              //sw_pos на момент заглушения
    uint32_t start_tick;            //тик старта потока
    uint32_t last_cmpl_tick;        //тик последнего completion
    uint32_t prev_cmpl_tick;        //тик предпоследнего (калибровка темпа)
    uint8_t  cmpl_seen;             //хоть один completion после старта
    uint8_t  prev_starve;       //для подсчета underrun-эпизодов

    //Верификация старта:
    //Если за ~0.4 с запуска позиция не двинулась при наличии данных —
    //перезапускаем поток (гонки переоткрытия звука на QEMU/первый байт, потерянный DSP;
    //на реальном железе тоже полезно)
    uint32_t start_polls;
    uint32_t start_retries;
    uint8_t  start_ok;

    //Резервный признак жизни тракта:
    //Счетчик канала 8237 меняется только при фактическом потреблении данных.
    //Хранится остаток до конца блока в байтах (16-битный канал: Слово*2)
    uint32_t last_dma_count;    //последнее чтение счетчика канала
    uint8_t  dma_moving;        //счетчик менялся после старта потока
    uint8_t  cmpl82_seen;       //0x82-комплишены хоть раз видели
    uint32_t dsp_wfail;         //таймауты записи в DSP (диагностика)

    //для микшера, Копирование значений (0..100) для mute/unmute
    uint8_t  vol_shadow[3];     //[MASTER, PCM, MIC]
    uint8_t  muted[3];

    //Высокий уровень (snd layer)
    uint8_t  pcm_open[SND_STREAM_COUNT];
    uint8_t  prepared;
    uint8_t  cfg_loaded;

    //сериализация ioctl
    volatile uint8_t busy;

    //рантайм ядра (пришивается sound_layer.c после driver_main)
    void  (*yield_ptr)(void);
    uint32_t (*get_ticks_ptr)(void);
    void *(*dma_alloc_ptr)(uint32_t size, uint32_t *phys_out);
    void  (*dma_free_ptr)(void *virt, uint32_t size);
    void  (*printf_ptr)(const char *fmt, ...);
    const drv_cfg_api_t *cfg_api;
} sb16_state_t;

static sb16_state_t st;
static snd_driver_t snd;
static description_driver_api_t descr_api;

//прототипы (нужны snd-ops и user_api)
static int  sb16_do_set_params(const snd_uparams_t *p);
static int  sb16_do_prepare(void);
static int  sb16_do_start(void);
static int  sb16_do_stop(void);
static void sb16_stream_arm(uint32_t stream_pos);
static void sb16_stream_resume(void);
static int  sb16_do_set_volume(const snd_uvolume_t *v);
static int  sb16_do_get_volume(snd_uvolume_t *v);
static int  sb16_do_set_mute(uint32_t channel, int mute);
static int  sb16_do_get_mute(uint32_t channel, int32_t *mute);
static int  sb16_do_apply_config(void);
static int  sb16_ioctl(void *user_priv, uint32_t op, void *uarg, uint32_t uarg_size);
static void sb16_timer_poll(void *user_priv);
//snd-операции
static int  sb16_pcm_open(void *priv, uint32_t stream);
static int  sb16_pcm_close(void *priv, uint32_t stream);
static int  sb16_pcm_hw_params(void *priv, uint32_t stream, const snd_pcm_params_t *params);
static int  sb16_pcm_prepare(void *priv, uint32_t stream);
static int  sb16_pcm_trigger(void *priv, uint32_t stream, int cmd);
static uint32_t sb16_pcm_pointer(void *priv, uint32_t stream);
static const snd_pcm_hw_info_t *sb16_pcm_get_hw_info(void *priv, uint32_t stream);
static uint32_t sb16_mixer_get_channels(void *priv);
static int  sb16_mixer_set_volume(void *priv, uint32_t channel, uint8_t left, uint8_t right);
static int  sb16_mixer_get_volume(void *priv, uint32_t channel, uint8_t *left, uint8_t *right);
static int  sb16_mixer_set_mute(void *priv, uint32_t channel, int mute);
static int  sb16_mixer_get_mute(void *priv, uint32_t channel, int *mute);

static const snd_pcm_hw_info_t sb16_hw_info =
{
    .formats       = SND_FMT_U8 | SND_FMT_S8 | SND_FMT_S16_LE,
    .rates_mask    = 0,                       //SND_RATE_CONT по rate_min..max
    .rate_min      = SB16_MIN_RATE,
    .rate_max      = SB16_MAX_RATE,
    .channels_min  = 1,
    .channels_max  = 2,
    .period_min    = 0,                       //период/буфер не проверяем:
    .period_max    = 0,                       //геометрия фиксирована кольцом
    .buffer_min    = 0,
    .buffer_max    = 0,
    .features      = SND_FEAT_DMA_RING | SND_FEAT_PLAYBACK | SND_FEAT_MIXER,
};

static const snd_pcm_ops_t sb16_pcm_ops =
{
    .version     = SND_LAYER_ABI_VERSION,
    .get_hw_info = sb16_pcm_get_hw_info,
    .open        = sb16_pcm_open,
    .close       = sb16_pcm_close,
    .hw_params   = sb16_pcm_hw_params,
    .prepare     = sb16_pcm_prepare,
    .trigger     = sb16_pcm_trigger,
    .pointer     = sb16_pcm_pointer,
    .transfer    = 0,     //DMA-кольцо, PIO нет
};

static const snd_mixer_ops_t sb16_mixer_ops =
{
    .version      = SND_LAYER_ABI_VERSION,
    .get_channels = sb16_mixer_get_channels,
    .set_volume   = sb16_mixer_set_volume,
    .get_volume   = sb16_mixer_get_volume,
    .set_mute     = sb16_mixer_set_mute,
    .get_mute     = sb16_mixer_get_mute,
    .set_rec_source = 0,
};

static drv_user_api_t sb16_user_api =
{
    .version    = DRV_USER_ABI_VERSION,
    .flags      = DRV_UF_IOCTL | DRV_UF_MMAP | DRV_UF_TIMER,
    .user_priv  = &st,
    .ioctl      = sb16_ioctl,
    .timer_poll = sb16_timer_poll,
};

// Хелперы

static void io_delay(void)
{
    //Порт 0x80 — POST-порт: чтение дает паузу ~1 мкс и безвредно
    for (volatile int i = 0; i < 8; i++) inb(0x80);
}

static inline volatile snd_uctl_t *ctl(void)
{
    return (volatile snd_uctl_t *)st.dma_va;
}

static inline uint8_t *ring_va(void)
{
    return (uint8_t *)st.dma_va + st.ring_off;
}

//Сериализация ioctl - cli-тест-и-установка без ожидания
static int busy_try_acquire(void)
{
    uint8_t got = 0;
    __asm__ __volatile__(
        "cli\n\t"
        "cmpb $0, %1\n\t"
        "jne 1f\n\t"
        "movb $1, %1\n\t"
        "movb $1, %0\n\t"
        "1:\n\t"
        "sti\n\t"
        : "=q"(got)
        : "m"(st.busy)
        : "memory", "cc");
    return got;
}

static void busy_release(void)
{
    st.busy = 0;
}

//DSP: низкоуровневый доступ (io передается явно — им пользуется детект на произвольной
//базе до фиксации st.io)

static int dsp_write_at(uint32_t io, uint8_t b)   //0 — ок, -1 — таймаут
{
    //Ждем освобождения буфера записи: bit7 порта io+0x0C == 0 (write buffer status)
    for (int i = 0; i < 100000; i++)
    {
        if ((inb(io + SB16_DSP_WRITE) & 0x80) == 0)
        {
            outb(io + SB16_DSP_WRITE, b);
            return 0;
        }
    }
    return -1;
}

static int dsp_read_at(uint32_t io, uint8_t *out) //0 — ок, -1 — таймаут
{
    for (int i = 0; i < 100000; i++)
    {
        if (inb(io + SB16_DSP_STATUS) & 0x80)
        {
            *out = inb(io + SB16_DSP_READ);
            return 0;
        }
    }
    return -1;
}

//dsp_write_at
static int dsp_write_diag(uint32_t io, uint8_t b, const char *what)
{
    if (dsp_write_at(io, b) == 0) return 0;
    st.dsp_wfail++;
    //if (st.printf_ptr)
    //   st.printf_ptr("SB16: DSP write timeout at %s (cmd %x)\n",
    //                  what, (uint32_t)b);
    return -1;
}

//Сброс DSP и чтение версии. 0 — ок (SB16 4.x), -1 — не ответил, -2 — ответил, но это не SB16 (DSP < 4.0)
static int dsp_probe(uint32_t io, uint8_t *maj, uint8_t *min)
{
    //классическая последовательность: 1, пауза >=3 мкс, 0, ждать 0xAA
    outb(io + SB16_DSP_RESET, 1);
    io_delay(); io_delay(); io_delay(); io_delay();
    outb(io + SB16_DSP_RESET, 0);

    //0xAA приходит в течение ~100 мкс; запас — единицы мс
    uint8_t b = 0;
    int got = 0;
    for (int i = 0; i < 200000 && !got; i++)
    {
        if (inb(io + SB16_DSP_STATUS) & 0x80)
        {
            b = inb(io + SB16_DSP_READ);
            got = 1;
        }
    }
    if (!got || b != 0xAA) return -1;

    if (dsp_write_at(io, SB16_CMD_VERSION)) return -1;
    uint8_t hi = 0, lo = 0;
    if (dsp_read_at(io, &hi)) return -1;
    if (dsp_read_at(io, &lo)) return -1;
    if (hi < 4) return -2;                  //SB8/SBPro — не наша цель (v1)
    if (maj) *maj = hi;
    if (min) *min = lo;
    return 0;
}

//  Микшер (index/data порты; значения инвертированы: 0 = громко)

static uint8_t mixer_read(uint8_t reg)
{
    outb(st.io + SB16_MIXER_ADDR, reg);
    return inb(st.io + SB16_MIXER_DATA);
}

static void mixer_write(uint8_t reg, uint8_t val)
{
    outb(st.io + SB16_MIXER_ADDR, reg);
    outb(st.io + SB16_MIXER_DATA, val);
}

//vol 0..100 -> инвертированное 3-битное поле (0 = громко)
static inline uint8_t vol_to_hw3(uint32_t vol)
{
    if (vol > 100) vol = 100;
    return (uint8_t)(7 - ((vol * 7 + 50) / 100));
}


//vol 0..100 -> инвертированное 2-битное поле (микрофон)
static inline uint8_t vol_to_hw2(uint32_t vol)
{
    if (vol > 100) vol = 100;
    return (uint8_t)(3 - ((vol * 3 + 50) / 100));
}

static inline uint32_t hw2_to_vol(uint8_t hw)
{
    hw &= 3;
    return ((uint32_t)(3 - hw) * 100 + 1) / 3;
}


//vol 0..100 -> линейное 5-битное поле CT1745 (0 = тихо, 31 = громко)
static inline uint8_t vol_to_hw5(uint32_t vol)
{
    if (vol > 100) vol = 100;
    return (uint8_t)(((vol * 31) + 50) / 100);
}

static inline uint32_t hw5_to_vol(uint8_t hw)
{
    hw &= 31;
    return ((uint32_t)hw * 100 + 15) / 31;
}

//Применение громкости мастер/ЦАП к микшеру SB16.
//Cначала SBPro-совместимые регистры (0x22/0x04, инвертированные
//3-битные поля — так понимает реальная железка), затем нативные
//5-битные регистры громкости ЦАП (0x30..0x33).
static void sb16_mixer_apply(int idx, uint32_t vl, uint32_t vr)
{
    uint8_t compat = (uint8_t)((vol_to_hw3(vl) << 5) | (vol_to_hw3(vr) << 1));
    if (idx == 0)
    {
        mixer_write(SB16_MIX_MASTER, compat);
        mixer_write(SB16_MIX_MSTL5,   (uint8_t)(vol_to_hw5(vl) << 3));
        mixer_write(SB16_MIX_MSTR5,   (uint8_t)(vol_to_hw5(vr) << 3));
    }
    else
    {
        mixer_write(SB16_MIX_VOICE, compat);
        mixer_write(SB16_MIX_VOICEL5, (uint8_t)(vol_to_hw5(vl) << 3));
        mixer_write(SB16_MIX_VOICER5, (uint8_t)(vol_to_hw5(vr) << 3));
    }
}

//Маршрутизация IRQ/DMA DSP через микшер - то же самое делает DOS-драйвер
//Creative (CTCM/SB16SET) при инициализации. Без этого 86Box гоняет DMA DSP
//через канал, выставленный в настройках карты, а не через тот, что мы
//запрограммировали в 8237 - при расхождении тракт молчит (карта "plays",
//динамик тишина). QEMU записи игнорирует, так что на него это не влияет.
static void sb16_mixer_route(void)
{
    uint8_t irqs = 0, dmas = 0;

    switch (st.irq)
    {
        case 2:  irqs = 0x01; break;
        case 5:  irqs = 0x02; break;
        case 7:  irqs = 0x04; break;
        case 10: irqs = 0x08; break;
        default: break;                 //нестандартный IRQ - не трогаем (джампер)
    }

    if (st.dma != SB16_DMA_NOCHAN)
    {
        static const uint8_t dma8_bits[4] = { 0x01, 0x02, 0x04, 0x08 };
        dmas |= dma8_bits[st.dma & 3];
    }
    if (st.hdma != SB16_DMA_NOCHAN)
    {
        static const uint8_t dma16_bits[8] = { 0, 0, 0, 0, 0, 0x20, 0x40, 0x80 };
        dmas |= dma16_bits[st.hdma & 7];
    }

    if (irqs) mixer_write(SB16_MIX_IRQSEL, irqs);
    if (dmas) mixer_write(SB16_MIX_DMASEL, dmas);

    //Читаем назад и докладываем: на 86Box/non-PnP читается фактическая
    //маршрутизация DSP (с учетом наших записей), на PnP-картах (ViBRA,
    //SB16 PnP) записи игнорируются до активации ISA PnP - расхождение
    //сразу видно в консоли загрузки.
    if (st.printf_ptr)
        st.printf_ptr("SB16: mixer route irq=%d dma=%d hdma=%d -> 0x80=%02x 0x81=%02x\n",
                      (int)st.irq, (int)st.dma, (int)st.hdma,
                      (int)mixer_read(SB16_MIX_IRQSEL),
                      (int)mixer_read(SB16_MIX_DMASEL));
}

//Человекочитаемая карточка: "SB16 DSP 4.5 @220h DMA1/5 (timer-poll)"
static void sb16_build_longname(void)
{
    char v[8];
    strcpy(snd.longname, "SB16 DSP ");
    uitoa(st.dsp_major, v, 10);  strcat(snd.longname, v);
    strcat(snd.longname, ".");
    uitoa(st.dsp_minor, v, 10);  strcat(snd.longname, v);
    strcat(snd.longname, " @");
    uitoa(st.io, v, 16);         strcat(snd.longname, v);
    strcat(snd.longname, "h DMA");
    uitoa(st.dma, v, 10);        strcat(snd.longname, v);
    strcat(snd.longname, "/");
    uitoa(st.hdma, v, 10);       strcat(snd.longname, v);
    strcat(snd.longname, " (timer-poll)");
}

//  ISA DMA (8237)

//Программирование канала:
//auto-init READ, буфер = кольцо целиком.
//8-битные каналы ведут счет в байтах, 16-битные — в словах, адрес -
//в словах ((phys >> 1) & 0xFFFF), страница в обоих случаях phys >> 16.
static void isa_dma_program(uint32_t ring_phys, uint32_t bytes, int use_hdma)
{
    if (!use_hdma)
    {
        uint8_t ch = st.dma;
        outb(ISA8_MASK, 0x04 | ch);                       //маска канала
        outb(ISA8_FF, 0);                                 //сброс flip-flop
        outb(ISA8_MODE, DMA_MODE_AUTO_READ | ch);
        outb(ISA8_ADDR(ch), (ring_phys >> 0) & 0xFF);
        outb(ISA8_ADDR(ch), (ring_phys >> 8) & 0xFF);
        outb(ISA8_CNT(ch), (bytes - 1) & 0xFF);
        outb(ISA8_CNT(ch), ((bytes - 1) >> 8) & 0xFF);
        outb(isa8_page[ch & 3], (ring_phys >> 16) & 0xFF);
        outb(ISA8_MASK, ch);                              //снять маску
    }
    else
    {
        uint8_t ch = st.hdma;
        uint32_t words = bytes / 2;
        outb(ISA16_MASK, 0x04 | (ch - 4));
        outb(ISA16_FF, 0);
        outb(ISA16_MODE, DMA_MODE_AUTO_READ | (ch - 4));
        outb(ISA16_ADDR(ch), ((ring_phys >> 1) >> 0) & 0xFF);
        outb(ISA16_ADDR(ch), ((ring_phys >> 1) >> 8) & 0xFF);
        outb(ISA16_CNT(ch), (words - 1) & 0xFF);
        outb(ISA16_CNT(ch), ((words - 1) >> 8) & 0xFF);
        outb(isa16_page[(ch - 4) & 3], (ring_phys >> 16) & 0xFF);
        outb(ISA16_MASK, (ch - 4));
    }
}

static void isa_dma_halt(int use_hdma)
{
    if (!use_hdma) outb(ISA8_MASK, 0x04 | st.dma);
    else           outb(ISA16_MASK, 0x04 | (st.hdma - 4));
}

//Статус-регистр своего контроллера 8237: биты 4-7 = запросы DREQ каналов активны,
//биты 0-3 = достигнут конец блока (TC).
//DREQ канала = 1 означает, что DSP действительно запустил передачу
//(QEMU: control -> hold_DREQ ставит бит в d->status)
static uint8_t isa_dma_status(int use_hdma)
{
    return use_hdma ? inb(ISA16_STATUS) : inb(ISA8_STATUS);
}

//Сколько осталось до конца блока DMA, в байтах (8-битный канал — байты;
//16-битный — QEMU возвращает остаток в словах, умножаем на 2)
static uint32_t isa_dma_count_left(int use_hdma)
{
    if (!use_hdma)
    {
        outb(ISA8_FF, 0);
        uint32_t lo = inb(ISA8_CNT(st.dma));
        uint32_t hi = inb(ISA8_CNT(st.dma));
        return (hi << 8) | lo;
    }
    else
    {
        outb(ISA16_FF, 0);
        uint32_t lo = inb(ISA16_CNT(st.hdma));
        uint32_t hi = inb(ISA16_CNT(st.hdma));
        return ((hi << 8) | lo) << 1;      //слова -> байты
    }
}

//  Конфигурация: /config/drivers/sb16.cfg (см. drv_config.h)

static void sb16_load_config(void)
{
    //дефолты = BIOS-дефолты Geode GX1 / QEMU sb16;
    //конфиг может не существовать (свежий образ) — это норма, cfg_* вернут дефолты
    st.io   = 0x220;
    st.irq  = 5;
    st.dma  = 1;
    st.hdma = 5;
    st.probe = 0;

    if (!st.cfg_api) return;                    //старое ядро без cfg_api

    cfg_file_t *cfg = st.cfg_api->open("/config/drivers/sb16.cfg",
                                       FS_OPEN_READ, true);
    if (!cfg) return;                           //файла нет — работаем на дефолтах

    st.io   = st.cfg_api->read_hex(cfg, "main", "io",   st.io);
    st.irq  = st.cfg_api->read_int(cfg, "main", "irq",  st.irq);
    int dma  = st.cfg_api->read_int(cfg, "main", "dma",  st.dma);
    int hdma = st.cfg_api->read_int(cfg, "main", "hdma", st.hdma);
    st.probe = st.cfg_api->read_bool(cfg, "main", "probe", false) ? 1 : 0;
    st.cfg_api->close(cfg);

    //Санитаризируем: канал 0 трактуем как "не задан"; io — только ISA-ряд
    st.dma  = (dma >= 1 && dma <= 3)   ? (uint8_t)dma  : SB16_DMA_NOCHAN;
    st.hdma = (hdma >= 5 && hdma <= 7) ? (uint8_t)hdma : SB16_DMA_NOCHAN;
    if ((st.io & 0x0F) || st.io < 0x200 || st.io > 0x2FF) st.io = 0x220;
}


//  Детект + инициализация железа

static int sb16_detect(void)
{
    st.enabled = 0;
    st.diag = SND_DIAG_NO_HW;
    st.diag_val = st.io;

    //1. Проба DSP на базовом адресе
    uint32_t found_io = 0;
    uint8_t maj = 0, min = 0;
    if (dsp_probe(st.io, &maj, &min) == 0)
    {
        found_io = st.io;
    }
    else if (st.probe)
    {
        //скан классического ISA-ряда (probe=1 в конфиге)
        for (uint32_t i = 0;
             i < sizeof(sb16_probe_list) / sizeof(sb16_probe_list[0]); i++)
        {
            uint32_t io = sb16_probe_list[i];
            if (io == st.io) continue;
            if (dsp_probe(io, &maj, &min) == 0)
            {
                found_io = io;
                break;
            }
        }
    }

    if (!found_io)
    {
        st.diag = SND_DIAG_NO_HW;
        st.diag_val = st.io;
        if (st.printf_ptr)
            st.printf_ptr("SB16: no DSP 0xAA at %x%s\n", st.io,
                          st.probe ? " (scanned)" : "");
        return -1;
    }

    st.io = found_io;

    //2. Это SB16 (DSP >= 4.0) — проверено внутри dsp_probe
    st.dsp_major = maj;
    st.dsp_minor = min;

    //3. Микшер: сброс, затем громкости по умолчанию.
    //Запись 0 в регистр 0x00 = сброс микшера к заводским значениям
    mixer_write(SB16_MIX_RESET, 0);
    //Максимальная громкость:
    //Совместимые регистры + нативные 5-битные ЦАП-регистры последними
    sb16_mixer_apply(0, 100, 100);
    sb16_mixer_apply(1, 100, 100);
    for (uint32_t k = 0; k < 3; k++) { st.vol_shadow[k] = 100; st.muted[k] = 0; }

    //4. Маршрутизация IRQ/DMA DSP по нашему конфигу (0x80/0x81):
    //без этого 86Box гоняет DMA через канал из настроек карты,
    //а не через тот, что мы программируем в 8237
    sb16_mixer_route();

    //3b. Самотест канала прогресса: DSP 0xF2/0xF3 ставит бит 8/16-бит IRQ
    //в микшер-регистре 0x82 без всякого DMA.
    dsp_write_at(st.io, SB16_CMD_IRQT8);
    uint8_t t8 = 0;
    for (int i = 0; i < 500 && !t8; i++)
    {
        io_delay();
        t8 = mixer_read(0x82) & 1;
    }
    inb(st.io + SB16_DSP_STATUS);                  //ack 8-бит
    dsp_write_at(st.io, SB16_CMD_IRQT16);
    uint8_t t16 = 0;
    for (int i = 0; i < 500 && !t16; i++)
    {
        io_delay();
        t16 = (uint8_t)((mixer_read(0x82) >> 1) & 1);
    }
    inb(st.io + SB16_DSP_IRQ16);                   //ack 16-бит
    //Самодиагностика 0x82 — видна на консоли при загрузке: если на машине
    //8/16-битный флаг не встал (нестандартный DSP/клон), трекинг позиций
    //уйдет на резервный путь (счетчик 8237), и это сразу видно здесь
    if (st.printf_ptr)
        st.printf_ptr("SB16: 0x82 selftest: 8=%d 16=%d%s\n",
                      (int)t8, (int)t16,
                      (t8 && t16) ? "" : " - POLL BROKEN (трекинг по счетчику DMA)");

    st.enabled = 1;
    st.path_dead[0][0] = st.path_dead[0][1] = 0;
    st.path_dead[1][0] = st.path_dead[1][1] = 0;
    st.diag = SND_DIAG_OK;
    st.diag_val = 0;
    if (st.printf_ptr)
        st.printf_ptr("SB16: DSP %d.%d @%x irq=%d dma=%d hdma=%d found\n",
                      (int)maj, (int)min, st.io, st.irq, st.dma, st.hdma);
    return 0;
}

//  DMA-регион (выделяется лениво: к первому prepare/GET_SHARED
//  sound_layer.c уже пришивает dma_alloc_ptr)

static int sb16_dma_init(void)
{
    if (st.dma_ready) return 0;
    if (!st.dma_alloc_ptr) return DRV_ERR_GENERIC;

    //Запас 128 КБ под выравнивание кольца на границу 128 КБ:
    //Тогда оно целиком в странице 16-битного канала (128 КБ) и в 64-КБ странице
    //8-битного (128К-выравнивание = 64К-выравнивание с нулевым смещением)
    uint32_t total = SB16_CTL_BYTES + SB16_RING_BYTES + 0x20000;
    uint32_t phys = 0;
    void *va = st.dma_alloc_ptr(total, &phys);
    if (!va) return DRV_ERR_NOMEM;

    uint32_t ring_phys = (phys + SB16_CTL_BYTES + 0x1FFFF) & ~0x1FFFFu;
    uint32_t ring_off  = ring_phys - phys;

    st.dma_va = va;
    st.dma_phys = phys;
    st.dma_alloc_size = total;
    st.ring_off = ring_off;
    st.dma_ready = 1;

    volatile snd_uctl_t *c = ctl();
    memset((void *)c, 0, SB16_CTL_BYTES);
    c->magic      = SND_UCTL_MAGIC;
    c->abi        = SND_UCTL_ABI;
    c->enabled    = st.enabled;
    c->rate       = st.rate;
    c->channels   = st.channels;
    c->format     = st.format;
    c->ring_off   = ring_off;
    c->ring_bytes = SB16_RING_BYTES;
    c->buf_bytes  = SB16_BUF_BYTES;
    c->nbufs      = SB16_NBUFS;
    c->features   = SND_FEAT_DMA_RING | SND_FEAT_PLAYBACK | SND_FEAT_MIXER;
    c->state      = SND_UST_STOPPED;

    //кольцо заполним тишиной (0 и для U8, и для S16 — тишина):
    //auto-init будет крутить тишину, пока Ring 3 не зальет данные
    memset(ring_va(), 0, SB16_RING_BYTES);

    //if (st.printf_ptr)
    //    st.printf_ptr("SB16: ring %d bytes @ phys %x (off %d)\n",
    //                  SB16_RING_BYTES, ring_phys, ring_off);
    return 0;
}

//  Управление потоком

static int sb16_do_set_params(const snd_uparams_t *p)
{
    if (!p) return DRV_ERR_BADARG;
    if (!st.enabled) return DRV_ERR_STATE;

    uint32_t rate = p->rate;
    if (rate < SB16_MIN_RATE) rate = SB16_MIN_RATE;
    if (rate > SB16_MAX_RATE) rate = SB16_MAX_RATE;
    if (p->channels != 1 && p->channels != 2) return SND_ERR_BADFORMAT;

    uint8_t use_hdma;
    if (p->format == SND_FMT_S16_LE) use_hdma = 1;
    else if (p->format == SND_FMT_U8 || p->format == SND_FMT_S8) use_hdma = 0;
    else return SND_ERR_BADFORMAT;              //v1: S16_LE / U8 / S8

    //16-битный режим требует hdma, 8-битный — dma
    if (use_hdma && st.hdma == SB16_DMA_NOCHAN) return DRV_ERR_STATE;
    if (!use_hdma && st.dma == SB16_DMA_NOCHAN) return DRV_ERR_STATE;
    //Основной путь не ожил после ретраев верификации — не принимаем эту комбинацию:
    //Приложение увидит SND_ERR_BADFORMAT и перейдет к следующей
    //(В примере sine.c: стерео S16 -> моно S16 -> стерео S8)
    if (st.path_dead[use_hdma ? 1 : 0][p->channels - 1])
        return SND_ERR_BADFORMAT;

    //смена параметров на лету запрещена
    volatile snd_uctl_t *c = st.dma_ready ? ctl() : 0;
    if (c && c->state == SND_UST_RUNNING) return DRV_ERR_STATE;

    st.rate = rate;
    st.channels = p->channels;
    st.format = p->format;
    st.use_hdma = use_hdma;
    return 0;
}

static int sb16_do_prepare(void)
{
    if (!st.enabled) return DRV_ERR_STATE;

    int rc = sb16_dma_init();
    if (rc) return rc;

    volatile snd_uctl_t *c = ctl();
    c->enabled = st.enabled;
    c->rate = st.rate;
    c->channels = st.channels;
    c->format = st.format;

    st.hw_pos = 0;
    st.blocks_done = 0;
    st.pos_base = 0;
    st.idle = 0;
    st.cmpl_seen = 0;
    st.start_retries = 0;
    st.prev_starve = 0;
    st.last_dma_count = 0;
    st.dma_moving = 0;
    st.cmpl82_seen = 0;
    st.dsp_wfail = 0;
    st.prepared = 1;
    c->sw_pos = 0;
    c->hw_pos = 0;
    c->underruns = 0;
    c->overruns = 0;
    c->state = SND_UST_STOPPED;
    return 0;
}

//Армирование тракта от позиции потока stream_pos.
//Окно DMA — всегда ровно кольцо (ring[0..RING)):
//Хвост длиной до одного прохода
//Порядок канонический: сначала DMA (до команды DSP — DREQ поднимется на готовый канал),
//затем 0xB6/0xC6 + режим + размер блока.
static void sb16_stream_arm(uint32_t stream_pos)
{
    uint32_t ring_phys = st.dma_phys + st.ring_off;
    uint32_t off = stream_pos % SB16_RING_BYTES;
    uint32_t base_pos = stream_pos - off;

    (void)off;
    isa_dma_program(ring_phys, SB16_RING_BYTES, st.use_hdma);
    //Базовая линия счетчика снята до команды 0xB6/0xC6, когда передача
    //еще не может идти;
    //Любое дальнейшее изменение = потребление данных
    st.last_dma_count = isa_dma_count_left(st.use_hdma);

    dsp_write_diag(st.io, st.use_hdma ? SB16_CMD_16AUTO : SB16_CMD_8AUTO,
                   "dma cmd");
    {
        //d1: bit4 = signed (S16_LE/S8), bit5 = stereo; U8 — unsigned
        uint8_t d1 = 0;
        if (st.format == SND_FMT_S16_LE || st.format == SND_FMT_S8) d1 |= 0x10;
        if (st.channels == 2) d1 |= 0x20;
        dsp_write_diag(st.io, d1, "mode");
        //размер блока: 8-бит - байты-1, 16-бит - сэмплов-1 (блок = кольцо)
        uint32_t blk = st.use_hdma ? (SB16_RING_BYTES / 2) : SB16_RING_BYTES;
        dsp_write_diag(st.io, (blk - 1) & 0xFF, "blk lo");
        dsp_write_diag(st.io, ((blk - 1) >> 8) & 0xFF, "blk hi");
    }

    st.blocks_done = 0;
    st.pos_base = base_pos;
    st.hw_pos = base_pos;
    st.dma_moving = 0;
    st.start_tick = st.get_ticks_ptr ? st.get_ticks_ptr() : 0;
    st.last_cmpl_tick = st.start_tick;
    st.prev_cmpl_tick = st.start_tick;
    st.start_polls = 0;
}

//Перезапуск тракта после заглушения (перебор):
//Данные появились — DSP запускается от границы кольца, отыгрывая хвост (до одного прохода),
//затем идет свежий материал.
//Учет позиций согласован: ring[k] = pos_base + k.
static void sb16_stream_resume(void)
{
    volatile snd_uctl_t *c = ctl();

    //частота переживает HALT, но перешлем для надежности (дешево)
    dsp_write_diag(st.io, SB16_CMD_RATE, "rate");
    dsp_write_diag(st.io, (st.rate >> 8) & 0xFF, "rate hi");
    dsp_write_diag(st.io, st.rate & 0xFF, "rate lo");

    sb16_stream_arm(c->sw_pos);

    st.cmpl_seen = 1;       //верификация старта уже пройдена
    st.start_ok = 1;
    st.idle = 0;
}

static int sb16_do_start(void)
{
    if (!st.enabled) return DRV_ERR_STATE;
    if (!st.prepared) return SND_ERR_NOTOPEN;
    if (!st.dma_ready && sb16_dma_init()) return DRV_ERR_NOMEM;

    volatile snd_uctl_t *c = ctl();

    //1. DSP: динамик, частота
    dsp_write_diag(st.io, SB16_CMD_SPKON, "spkon");
    dsp_write_diag(st.io, SB16_CMD_RATE, "rate");
    dsp_write_diag(st.io, (st.rate >> 8) & 0xFF, "rate hi");
    dsp_write_diag(st.io, st.rate & 0xFF, "rate lo");

    //2. Тракт от первого непроигранного байта: после prepare это кольцо с нуля
    //   (preload), после STOP/START — продолжение с достигнутой позиции
    st.cmpl_seen = 0;
    st.cmpl82_seen = 0;
    st.start_ok = 0;
    st.idle = 0;
    sb16_stream_arm(st.hw_pos);

    //Разовый телеметрический вывод старта тракта
    /*if (st.printf_ptr)
        st.printf_ptr("SB16: start %dHz ch%d fmt%02x %sDMA ring@%x blk%d\n",
                      (int)st.rate, (int)st.channels, (int)st.format,
                      st.use_hdma ? "H" : "L", st.dma_phys + st.ring_off,
                      st.use_hdma ? (SB16_RING_BYTES / 2) : SB16_RING_BYTES);
    */
    c->state = SND_UST_RUNNING;
    return 0;
}

static int sb16_do_stop(void)
{
    if (!st.enabled) return DRV_ERR_STATE;

    volatile snd_uctl_t *c = st.dma_ready ? ctl() : 0;

    dsp_write_at(st.io, st.use_hdma ? SB16_CMD_HALT16 : SB16_CMD_HALT8);
    dsp_write_at(st.io, st.use_hdma ? SB16_CMD_EXIT16 : SB16_CMD_EXIT8);
    isa_dma_halt(st.use_hdma);
    dsp_write_at(st.io, SB16_CMD_SPKOFF);
    st.idle = 0;

    //ack неотработанных IRQ-битов DSP:
    //чтение 0x0E (8-бит) и 0x0F (16-бит) сбрасывает биты в микшер-регистре 0x82
    //и снимает линию IRQ (биты копятся там даже при замаскированной в PIC линии)
    inb(st.io + SB16_DSP_STATUS);
    inb(st.io + SB16_DSP_IRQ16);

    if (c) c->state = SND_UST_STOPPED;
    return 0;
}

//  Позиция железа: timer_poll (IRQ0)
//
//  Прогресс считается по IRQ-статусу DSP (микшер-регистр 0x82, чтение без побочных эффектов):
//  бит ставится железом, когда блок данных доставлен потребителю
//  (на QEMU — принят аудио-движком, на реальном SB16 — передан по DMA до конца).
//  Кольцо = один блок auto-init, поэтому завершение блока = полный проход кольца.
//  Внутри прохода позиция интерполируется по тикам между двумя последними завершениями
//  (чистая калибровка, знание частоты тиков не нужно).
//  Счетчик канала 8237 используется как резервный источник позиции/прогресса:
//  двигается только при фактическом потреблении данных голосом.

static void sb16_timer_poll(void *user_priv)
{
    (void)user_priv;
    if (!st.enabled || !st.dma_ready) return;

    volatile snd_uctl_t *c = ctl();
    if (c->state != SND_UST_RUNNING)
    {
        st.blocks_done = 0;
        st.cmpl_seen = 0;
        st.idle = 0;
        return;
    }

    //0. Перебор (overrun):
    //   Весь записанный материал проигран, а auto-init продолжает крутить старое кольцо -
    //   без вмешательства hw_pos убегает от sw_pos на миллионы байт, беззнаковая разница sw-hw
    //   заворачивается, и Ring 3 видит кольцо "полным" навечно (зависание после конца трека).
    if (st.idle)
    {
        if ((int32_t)(c->sw_pos - st.idle_pos) > 0)
            sb16_stream_resume();       //данные пришли — перезапуск тракта
        else
            c->hw_pos = c->sw_pos;      //публикуем "все записанное проиграно"
        return;                         //DMA заглушен — учет не ведем
    }

    uint32_t now = st.get_ticks_ptr ? st.get_ticks_ptr() : 0;

    //1. Читаем 0x82;
    //Если бит нашего направления стоит — блок доставлен:
    //ack через чтение 0x0E (8 бит) / 0x0F (16 бит), это же снимает линию IRQ
    uint8_t mix = mixer_read(0x82);
    uint8_t cmpl_bit = st.use_hdma ? 2 : 1;
    if (mix & cmpl_bit)
    {
        //Первое завершение блока:
        //Докладываем, чем оно подтверждено (бит 0x82 или ход счетчика 8237) - расхождение с ожидаемым сразу видно на консоли нестандартных реализаций SB16
        /*if (!st.cmpl_seen && st.printf_ptr)
            st.printf_ptr("SB16: first block done via %s, cnt_left=%d\n",
                          (mix & cmpl_bit) ? "mix82" : "cnt",
                          isa_dma_count_left(st.use_hdma));
        */
        inb(st.io + (st.use_hdma ? SB16_DSP_IRQ16 : SB16_DSP_STATUS));
        st.prev_cmpl_tick = st.last_cmpl_tick;
        st.last_cmpl_tick = now;
        st.blocks_done++;
        if (!st.cmpl_seen) st.cmpl_seen = 1;
        st.cmpl82_seen = 1;
    }

    //1b. Резервный признак жизни - счетчик канала 8237 меняется только при фактическом потреблении
    //    данных (в QEMU SB_readDMA пишет позицию в now[COUNT], реальный 8237 тоже убывает).
    //    Перескок остатка наверх = конец прохода кольца:
    //Заменяем им 0x82, пока тот ни разу не сработал
    uint32_t cnt = isa_dma_count_left(st.use_hdma);
    if (cnt != st.last_dma_count)
    {
        if (!st.cmpl82_seen &&
            cnt > st.last_dma_count + (SB16_RING_BYTES / 2))
        {
            //Первый ход счетчика без бита 0x82 - путь жив, но IRQ-статус молчит
            //(важная улика для нестандартных реализаций SB16)
            /*if (!st.cmpl_seen && st.printf_ptr)
                st.printf_ptr("SB16: first block done via cnt (no mix82), cnt_left=%d\n",
                              (int)cnt);*/
            st.blocks_done++;
            st.prev_cmpl_tick = st.last_cmpl_tick;
            st.last_cmpl_tick = now;
        }
        st.dma_moving = 1;
        if (!st.cmpl_seen) st.cmpl_seen = 1;
        st.last_dma_count = cnt;
    }

    //2. hw_pos = pos_base + blocks_done * кольцо + доля текущего прохода.
    //   Байт/тик для номинала (до калибровки): 100 Гц по IRQ0
    uint32_t frame_bytes = (st.channels == 2 ? 2u : 1u) *
                           (st.format == SND_FMT_S16_LE ? 2u : 1u);
    uint32_t bytes_per_tick = (st.rate * frame_bytes) / 100;
    if (bytes_per_tick == 0) bytes_per_tick = 1;

    uint32_t pos_in_pass;
    if (st.dma_moving)
    {
        //Точная позиция внутри прохода из счетчика 8237 (честнее тиковой
        //интерполяции; мусорное значение счетчика прижимаем к нулю)
        uint32_t in_pass = (cnt >= SB16_RING_BYTES)
                             ? 0 : (SB16_RING_BYTES - cnt);
        if (in_pass > SB16_RING_BYTES - 1) in_pass = SB16_RING_BYTES - 1;
        pos_in_pass = in_pass;
    }
    else if (st.blocks_done >= 2 && st.last_cmpl_tick > st.prev_cmpl_tick)
    {
        //Калиброванный темп:
        //Тиков на один проход -> байт на тик
        uint32_t span = st.last_cmpl_tick - st.prev_cmpl_tick;
        uint32_t el = now - st.last_cmpl_tick;
        if (el >= span) el = span - 1;      //не забегаем вперед прохода
        uint32_t bpt = (SB16_RING_BYTES + span / 2) / span;
        if (bpt == 0) bpt = 1;
        pos_in_pass = el * bpt;
        if (pos_in_pass > SB16_RING_BYTES - 1)
            pos_in_pass = SB16_RING_BYTES - 1;
    }
    else
    {
        //До двух завершений:
        //Привязка в начале — старт потока (или первый completion),
        //темп — номинальные 100 Гц
        uint32_t anchor = st.cmpl_seen ? st.last_cmpl_tick : st.start_tick;
        uint32_t el = now - anchor;
        pos_in_pass = el * bytes_per_tick;
        if (pos_in_pass > SB16_RING_BYTES - 1)
            pos_in_pass = SB16_RING_BYTES - 1;  //ждем первый completion
    }

    uint32_t played = st.pos_base + st.blocks_done * SB16_RING_BYTES + pos_in_pass;
    if ((int32_t)(played - st.hw_pos) >= 0)     //монотонность
        st.hw_pos = played;

    //Перебор обнаружен:
    //Потребление ушло за sw_pos — глушим тракт.
    //HALT+EXIT — та же пара, что в do_stop; биты 0x82 ack’аем, чтобы
    //после resume старый completion не прибавил фантомный блок.
    if ((int32_t)(st.hw_pos - c->sw_pos) > 0)
    {
        dsp_write_at(st.io, st.use_hdma ? SB16_CMD_HALT16 : SB16_CMD_HALT8);
        dsp_write_at(st.io, st.use_hdma ? SB16_CMD_EXIT16 : SB16_CMD_EXIT8);
        isa_dma_halt(st.use_hdma);
        inb(st.io + (st.use_hdma ? SB16_DSP_IRQ16 : SB16_DSP_STATUS));
        st.idle = 1;
        st.idle_pos = c->sw_pos;
        c->hw_pos = c->sw_pos;
    }
    else
    {
        //Условие перебора выше ложно — публикуем честную позицию потребления
        c->hw_pos = st.hw_pos;
    }

    //3. Верификация старта:
    //   Если за дедлайн (две длительности блока + 0.2 с, в тиках по номиналу)
    //   ни одного завершения — путь не доставляет данные.
    //   Тихо перезапускаем поток (повтор DSP-цепочки, Ring 3 не трогаем),
    //   максимум два раза, затем фиксируем смерть комбинации (формат x каналы) и останавливаемся
    if (!st.start_ok)
    {
        if (st.cmpl_seen)
        {
            st.start_ok = 1;
        }
        else if (++st.start_polls >
                 (SB16_RING_BYTES / bytes_per_tick) * 2 + 20)
        {
            if (st.start_retries < 2)
            {
                //Тихий перезапуск:
                //Повторяем DSP-последовательность старта и программирование DMA
                //(клиентские данные в кольце целы)
                st.start_retries++;
                st.start_polls = 0;
                sb16_do_start();
                return;
            }
            //результат тот же после двух перезапусков: Путь мертв.
            /*if (st.printf_ptr)
                st.printf_ptr("SB16: stall diag: 82=%x dstat=%x cnt=%d "
                              "move=%d wfail=%d\n",
                              (uint32_t)mixer_read(0x82),
                              (uint32_t)isa_dma_status(st.use_hdma),
                              isa_dma_count_left(st.use_hdma),
                              (int)st.dma_moving, st.dsp_wfail);*/
            st.path_dead[st.use_hdma ? 1 : 0][st.channels - 1] = 1;
            sb16_do_stop();
        }
    }

    //underrun: Производитель звука не успел (кольцо крутит старое/тишину)
    if (c->sw_pos <= st.hw_pos)
    {
        if (!st.prev_starve) c->underruns++;
        st.prev_starve = 1;
    }
    else
    {
        st.prev_starve = 0;
    }
}

//  Микшер: do_* (busy-обертки в ioctl/snd-ops)

static int sb16_vol_index(uint32_t channel)
{
    switch (channel)
    {
    case SND_MIX_CH_MASTER: return 0;
    case SND_MIX_CH_PCM:    return 1;
    case SND_MIX_CH_MIC:    return 2;
    default: return -1;
    }
}

static int sb16_do_set_volume(const snd_uvolume_t *v)
{
    if (!v) return DRV_ERR_BADARG;
    if (!st.enabled) return DRV_ERR_STATE;
    int idx = sb16_vol_index(v->channel);
    if (idx < 0) return DRV_ERR_BADARG;

    if (idx == 2)
    {
        mixer_write(SB16_MIX_MIC, vol_to_hw2(v->left));
        st.vol_shadow[2] = (v->left > 100) ? 100 : v->left;
        return 0;
    }

    //Совместимые регистры первыми, нативные 5-битные последними (см. выше)
    sb16_mixer_apply(idx, v->left, v->right);
    st.vol_shadow[idx] = (v->left > 100) ? 100 : v->left;
    st.muted[idx] = 0;
    return 0;
}

static int sb16_do_get_volume(snd_uvolume_t *v)
{
    if (!v) return DRV_ERR_BADARG;
    if (!st.enabled) return DRV_ERR_STATE;
    int idx = sb16_vol_index(v->channel);
    if (idx < 0) return DRV_ERR_BADARG;

    if (idx == 2)
    {
        uint32_t vol = hw2_to_vol(mixer_read(SB16_MIX_MIC));
        v->left = v->right = (uint8_t)vol;
        return 0;
    }

    uint8_t l5 = mixer_read(idx == 0 ? SB16_MIX_MSTL5 : SB16_MIX_VOICEL5);
    uint8_t r5 = mixer_read(idx == 0 ? SB16_MIX_MSTR5 : SB16_MIX_VOICER5);
    v->left  = (uint8_t)hw5_to_vol(l5 >> 3);
    v->right = (uint8_t)hw5_to_vol(r5 >> 3);
    return 0;
}

static int sb16_do_set_mute(uint32_t channel, int mute)
{
    if (!st.enabled) return DRV_ERR_STATE;
    int idx = sb16_vol_index(channel);
    if (idx < 0 || idx == 2) return DRV_ERR_BADARG;   //mic-mute в v1 нет

    st.muted[idx] = mute ? 1 : 0;
    if (mute)
    {
        //mute-регистра у SB16 нет:
        //прижимаем тракт к тишине - совместимые регистры в "тише всего" (инвертированные поля = 7),
        //нативные 5-битные ЦАП-регистры в 0 (примерно −62 дБ каждый;
        //цепочка voice x master дает гарантированную тишину в обеих конвенциях)
        sb16_mixer_apply(idx, 0, 0);
    }
    else
    {
        sb16_mixer_apply(idx, st.vol_shadow[idx], st.vol_shadow[idx]);
    }
    return 0;
}

static int sb16_do_get_mute(uint32_t channel, int32_t *mute)
{
    if (!mute) return DRV_ERR_BADARG;
    int idx = sb16_vol_index(channel);
    if (idx < 0 || idx == 2) return DRV_ERR_BADARG;
    *mute = st.muted[idx];
    return 0;
}

//  Перезагрузка конфига + переинициализация (SB16_OP_APPLY_CONFIG):
//  sbconfig правит файл и просит драйвер применить параметры на лету

static int sb16_do_apply_config(void)
{
    volatile snd_uctl_t *c = st.dma_ready ? ctl() : 0;
    if (c && c->state == SND_UST_RUNNING) return DRV_ERR_STATE;

    if (st.dma_ready) sb16_do_stop();

    sb16_load_config();
    st.cfg_loaded = 1;

    if (sb16_detect() == 0)
    {
        sb16_build_longname();
        snd.pcm = &sb16_pcm_ops;
        snd.mixer = &sb16_mixer_ops;
        snd.debug1 = SND_DIAG_OK;
        snd.debug2 = 0;
    }
    else
    {
        strcpy(snd.longname, "Sound Blaster 16 (not found)");
        snd.pcm = 0;
        snd.mixer = 0;
        snd.debug1 = st.diag;
        snd.debug2 = st.diag_val;
    }

    if (st.dma_ready)
        ctl()->enabled = st.enabled;
    return 0;
}

//  Ring 3 ioctl

static int sb16_ioctl(void *user_priv, uint32_t op, void *uarg, uint32_t uarg_size)
{
    (void)user_priv;
    volatile snd_uctl_t *c = st.dma_ready ? ctl() : 0;

    switch (op)
    {
    case DRV_IOCTL_GET_SHARED:
        if (!st.enabled) return DRV_ERR_STATE;
        if (!st.dma_ready)
        {
            if (!busy_try_acquire()) return DRV_ERR_BUSY;
            int rc = sb16_dma_init();
            busy_release();
            if (rc) return rc;
        }
        if (!uarg || uarg_size < sizeof(drv_shared_map_t)) return DRV_ERR_BADARG;
        {
            drv_shared_map_t *m = (drv_shared_map_t *)uarg;
            m->phys    = st.dma_phys;
            m->size    = st.ring_off + SB16_RING_BYTES;
            m->flags   = DRV_SHARED_UC;       //DMA-память: uncached-алиас
            m->user_va = 0;                   //заполнит менеджер
        }
        return 0;

    //---------------- Универсальные звуковые оп-коды (SND_UOP_*) -------

    case SND_UOP_GET_INFO:                  //arg = snd_uctl_t* (снимок)
        if (!uarg || uarg_size < sizeof(snd_uctl_t)) return DRV_ERR_BADARG;
        if (!c) return DRV_ERR_STATE;       //нет shared-блока: сначала GET_SHARED
        {
            snd_uctl_t *o = (snd_uctl_t *)uarg;
            for (uint32_t i = 0; i < sizeof(snd_uctl_t) / 4; i++)
                ((uint32_t *)o)[i] = ((const volatile uint32_t *)c)[i];
        }
        return 0;

    case SND_UOP_GET_HW:                    //arg = snd_pcm_hw_info_t*
        if (!uarg || uarg_size < sizeof(snd_pcm_hw_info_t)) return DRV_ERR_BADARG;
        *(snd_pcm_hw_info_t *)uarg = sb16_hw_info;
        return 0;

    case SND_UOP_SET_PARAMS:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            int rc = sb16_do_set_params((snd_uparams_t *)uarg);
            busy_release();
            return rc;
        }

    case SND_UOP_PREPARE:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            int rc = sb16_do_prepare();
            busy_release();
            return rc;
        }

    case SND_UOP_START:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            int rc = sb16_do_start();
            busy_release();
            return rc;
        }

    case SND_UOP_STOP:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            int rc = sb16_do_stop();
            busy_release();
            return rc;
        }

    case SND_UOP_SET_VOLUME:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            int rc = sb16_do_set_volume((snd_uvolume_t *)uarg);
            busy_release();
            return rc;
        }

    case SND_UOP_GET_VOLUME:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            int rc = sb16_do_get_volume((snd_uvolume_t *)uarg);
            busy_release();
            return rc;
        }

    case SND_UOP_SET_MUTE:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            snd_umute_t *p = (snd_umute_t *)uarg;
            int rc = p && uarg_size >= sizeof(snd_umute_t)
                     ? sb16_do_set_mute(p->channel, (int)p->mute)
                     : DRV_ERR_BADARG;
            busy_release();
            return rc;
        }

    case SND_UOP_GET_MUTE:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            snd_umute_t *p = (snd_umute_t *)uarg;
            int rc = p && uarg_size >= sizeof(snd_umute_t)
                     ? sb16_do_get_mute(p->channel, &p->mute)
                     : DRV_ERR_BADARG;
            busy_release();
            return rc;
        }

    //---------------- приватные оп-коды (база 0x110) --------------------

    case SB16_OP_GET_INFO:
        if (!uarg || uarg_size < sizeof(sb16_info_t)) return DRV_ERR_BADARG;
        {
            sb16_info_t *i = (sb16_info_t *)uarg;
            i->abi        = SB16_CTL_ABI;
            i->enabled    = st.enabled;
            i->dsp_major  = st.dsp_major;
            i->dsp_minor  = st.dsp_minor;
            i->io         = st.io;
            i->irq        = st.irq;
            i->dma        = st.dma;
            i->hdma       = st.hdma;
            i->rate       = st.rate;
            i->channels   = st.channels;
            i->format     = st.format;
            i->state      = c ? c->state : SND_UST_STOPPED;
            i->hw_pos     = st.hw_pos;
            i->diag       = st.diag;
            i->diag_val   = st.diag_val;
            i->hdma_broken = (st.path_dead[1][0] || st.path_dead[1][1]) ? 1 : 0;
        }
        return 0;

    case SB16_OP_APPLY_CONFIG:
        if (!busy_try_acquire()) return DRV_ERR_BUSY;
        {
            int rc = sb16_do_apply_config();
            busy_release();
            return rc;
        }

    default:
        return DRV_ERR_BADARG;
    }
}

//  snd-операции (высокоуровневый слой sound_layer.c;
//  клиенты из ядра пока отсутствуют, но слой должен работать при любом пути регистрации)

static int sb16_pcm_open(void *priv, uint32_t stream)
{
    sb16_state_t *s = priv;
    if (stream >= SND_STREAM_COUNT) return SND_ERR_BADARG;
    if (stream == SND_STREAM_CAPTURE) return SND_ERR_UNSUPPORTED;   //v1: Только playback
    if (!s->enabled) return SND_ERR_NODEV;
    s->pcm_open[stream] = 1;
    return SND_OK;
}

static int sb16_pcm_close(void *priv, uint32_t stream)
{
    sb16_state_t *s = priv;
    if (stream >= SND_STREAM_COUNT) return SND_ERR_BADARG;
    if (s->pcm_open[stream] && s->enabled && s->prepared)
        sb16_do_stop();
    s->pcm_open[stream] = 0;
    return SND_OK;
}

static const snd_pcm_hw_info_t *sb16_pcm_get_hw_info(void *priv, uint32_t stream)
{
    (void)priv; (void)stream;
    return &sb16_hw_info;
}

static int sb16_pcm_hw_params(void *priv, uint32_t stream, const snd_pcm_params_t *params)
{
    (void)stream;
    sb16_state_t *s = priv;
    if (!params) return SND_ERR_BADARG;
    if (!busy_try_acquire()) return SND_ERR_BUSY;
    snd_uparams_t p;
    p.rate = params->rate;
    p.channels = params->channels;
    p.format = params->format;
    int rc = sb16_do_set_params(&p);
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int sb16_pcm_prepare(void *priv, uint32_t stream)
{
    (void)stream;
    sb16_state_t *s = priv;
    if (!busy_try_acquire()) return SND_ERR_BUSY;
    int rc = sb16_do_prepare();
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int sb16_pcm_trigger(void *priv, uint32_t stream, int cmd)
{
    (void)stream;
    sb16_state_t *s = priv;
    if (!busy_try_acquire()) return SND_ERR_BUSY;
    int rc;
    switch (cmd)
    {
    case SND_TRIGGER_START:
    case SND_TRIGGER_RESUME:
        rc = sb16_do_start();
        break;
    case SND_TRIGGER_STOP:
    case SND_TRIGGER_PAUSE:
        rc = sb16_do_stop();
        break;
    default:
        rc = SND_ERR_BADARG;
    }
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static uint32_t sb16_pcm_pointer(void *priv, uint32_t stream)
{
    (void)stream;
    sb16_state_t *s = priv;
    if (!s->enabled || !s->dma_ready) return 0xFFFFFFFFu;
    return s->hw_pos % SB16_RING_BYTES;
}

static uint32_t sb16_mixer_get_channels(void *priv)
{
    (void)priv;
    return SND_MIX_CH_MASTER | SND_MIX_CH_PCM | SND_MIX_CH_MIC;
}

static int sb16_mixer_set_volume(void *priv, uint32_t channel, uint8_t left, uint8_t right)
{
    (void)priv;
    if (!busy_try_acquire()) return SND_ERR_BUSY;
    snd_uvolume_t v = { channel, left, right };
    int rc = sb16_do_set_volume(&v);
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int sb16_mixer_get_volume(void *priv, uint32_t channel, uint8_t *left, uint8_t *right)
{
    (void)priv;
    if (!busy_try_acquire()) return SND_ERR_BUSY;
    snd_uvolume_t v; v.channel = channel;
    int rc = sb16_do_get_volume(&v);
    busy_release();
    if (rc == 0) { *left = v.left; *right = v.right; }
    return (rc == 0) ? SND_OK : rc;
}

static int sb16_mixer_set_mute(void *priv, uint32_t channel, int mute)
{
    (void)priv;
    if (!busy_try_acquire()) return SND_ERR_BUSY;
    int rc = sb16_do_set_mute(channel, mute);
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int sb16_mixer_get_mute(void *priv, uint32_t channel, int *mute)
{
    (void)priv;
    if (!busy_try_acquire()) return SND_ERR_BUSY;
    int32_t m = 0;
    int rc = sb16_do_get_mute(channel, &m);
    busy_release();
    if (rc == 0) *mute = (int)m;
    return (rc == 0) ? SND_OK : rc;
}

//  Рантайм:
//  Перенос пришитых ядром указателей в рабочий контекст.
//  driver_main выполняется до пришивки, поэтому работает только с портами и своей статикой -
//  все остальное появляется в late_init

static void sb16_sync_runtime(void)
{
    if (snd.yield_ptr     && !st.yield_ptr)     st.yield_ptr     = snd.yield_ptr;
    if (snd.get_ticks_ptr && !st.get_ticks_ptr) st.get_ticks_ptr = snd.get_ticks_ptr;
    if (snd.dma_alloc_ptr && !st.dma_alloc_ptr) st.dma_alloc_ptr = snd.dma_alloc_ptr;
    if (snd.dma_free_ptr  && !st.dma_free_ptr)  st.dma_free_ptr  = snd.dma_free_ptr;
    if (snd.printf_ptr    && !st.printf_ptr)    st.printf_ptr    = snd.printf_ptr;
    if (snd.cfg_api       && !st.cfg_api)       st.cfg_api       = snd.cfg_api;
}

//  late_init: конфиг + детект + карточка (рантайм уже пришит)

static int sb16_late_init(void *priv)
{
    (void)priv;
    sb16_sync_runtime();
    sb16_load_config();
    st.cfg_loaded = 1;

    if (sb16_detect() == 0)
    {
        sb16_build_longname();
        snd.pcm = &sb16_pcm_ops;
        snd.mixer = &sb16_mixer_ops;
        snd.debug1 = SND_DIAG_OK;
        snd.debug2 = 0;
    }
    else
    {
        strcpy(snd.longname, "Sound Blaster 16 (not found)");
        snd.pcm = 0;
        snd.mixer = 0;
        snd.debug1 = st.diag;
        snd.debug2 = st.diag_val;
    }
    return 0;
}

//  Точка входа драйвера

void driver_main(struct boot_info *boot)
{
    (void)boot;
    memset(&st, 0, sizeof(st));
    memset(&snd, 0, sizeof(snd));
    memset(&descr_api, 0, sizeof(descr_api));

    //Железо не трогаем здесь:
    //driver_main идет до пришивки рантайма.
    //Конфиг (/config/drivers/sb16.cfg через cfg_api) и детект DSP -
    //в late_init, который sound_layer.c зовет при регистрации
    st.dma = SB16_DMA_NOCHAN;
    st.hdma = SB16_DMA_NOCHAN;
    st.diag = SND_DIAG_NO_HW;
    st.diag_val = 0x220;

    //snd_driver_t для sound_layer.c
    snd.version  = SND_LAYER_ABI_VERSION;
    strcpy(snd.name, "sb16");
    strcpy(snd.longname, "Sound Blaster 16 (detect pending)");
    snd.flags    = SND_FEAT_DMA_RING | SND_FEAT_PLAYBACK | SND_FEAT_MIXER;
    snd.priority = 12;              //на Geode SB16 — приоритет выше ac97 (10)
    snd.priv     = &st;
    snd.user_api = &sb16_user_api;
    snd.late_init = sb16_late_init;
    //snd.debug1/debug2 заполнит late_init

    descr_api.type = DESCR_SOUND_DRIVER;
    descr_api.struct_ptr = (void *)&snd;
}


description_driver_api_t *driver_get_api(void)
{
    return &descr_api;
}
