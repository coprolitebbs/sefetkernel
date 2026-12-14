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

//ac97_driver.c — драйвер звукового контроллера AC'97 (Intel ICH0/ICHx).
//
//Конфигурации, на которых тестировалось:
//  QEMU (-device AC97)        8086:2415  ICH0   — кодек готов сразу;
//  Panasonic CF-18            8086:266E  ICH6M  — кодек SigmaTel STAC9750/51
//                                           (SigmaTel C-Major Audio);
//  поиск — по классу 0x0401, так что покрывает весь ряд ICHx без списков
//  PCI device ID.
//Для нестандартных машин порты можно задать силой через
//  /config/drivers/ac97.cfg (force_nam/force_nabm, см. ac97_read_config).
//
//Особенность реальных ICH4..ICH7 (82801DB/EB/FB/GB, 266E ICH6M — CF-18):
//
//1) PCI Power Management. Ноутбучный BIOS может оставить аудио-функцию
//   в D3hot, тогда AC-link не тактируется, GLOB_STA.BCS ("bit
//   clock stopped") висит как 1, кодек молчит, сколько ни делай cold reset.
//   Поэтому первым делом через PM capability (cap ID 0x01) ставим D0
//   (как pci_set_power_state в Linux/FreeBSD перед инициализацией).
//
//2) PCR ненадежен. При включенном bus master на ICH4..7 GLOB_STA.PCR
//   (primary codec ready) может никогда не встать, хотя кодек жив и
//   отвечает по NAM. Поэтому, если PCI vendor == 8086 и линк жив (BCS=0),
//   отсутствие PCR не фатально — решает проба vendor ID.
//
//3) BCS — настоящий индикатор "линк мертв". GLOB_STA=0x0870000 в логе загрузки
//   расшифровывается так:
//   биты 20-22 — RO-биты возможностей чипа (MULTICHAN_CAP/PCM_20BIT, это норма),
//   а BCS (бит 27) — бит-клок линка остановлен.
//   Если BCS не снялся после всех схем ресета, пробы кодека бессмысленны — сообщаем NOT_READY сразу.
//
//4) Cold reset — три схемы по очереди (первая поднявшая линк
//   выигрывает): (0) FreeBSD/текущая — линк включен (SHUT очищен),
//   затем импульс COLD, как в Linux intel8x0; (1) datasheet-стиль —
//   линк предварительно выключен (SHUT=1), COLD при остановленном
//   линке, затем линк включается обратно — так заводятся машины, где
//   BIOS оставил линк выключенным (GLOB_STA=8700000, кейс CF-18);
//   (2) SHUT-тоггл без сброса кодека.
//
//5) STAC9750/51 (CF-18) — кодек БЕЗ VRA, фиксированный 48 кГц: DMA на 48 кГц
//   стерео идет и играет (beep), но попытка SET_PARAMS(44100) честно
//   отклоняется (DRV_ERR_UNSUPPORTED). Поэтому бит EACS.VRA проверяется
//   пробой записи рег. 2C (AC97_RATE_PROBE, как snd_ac97_determine_rates
//   в Linux), а Ring 3-клиенты обязаны откатываться на фактическую
//   частоту из ctl->rate (sine, modplay — делают; beep — просит 48 кГц сразу)
//
//Справочная литература: Linux intel8x0, FreeBSD snd_ich, эмуляция QEMU;
//код писан с оглядкой на Intel ICHx datasheet и AC'97 2.x spec найденные в интернетах.
//
//Диагностика v2: бит 31 в diag_val (на экране загрузки «val=8xxxxxxx») — маркер нового детекта
//
//Архитектура (см. также drivers/include_drivers/driver_sound_layer.h и
//userspace/include/ac97_user.h):
//
//  1. Драйвер — обычный .drv-модуль (DRV1), грузится из /adrv по boot.cfg,
//     отдает ядру snd_driver_t (DESCR_SOUND_DRIVER) -> sound_layer.c, и
//     drv_user_api_t (ioctl + timer_poll + shared-память) -> drv_user.c.
//
//  2. Воспроизведение — нулевое копирование через BDL-кольцо контроллера:
//     DMA-регион из kernel_usb_dma_alloc (физически непрерывные страницы,
//     uncached + wbinvd) делится на control-блок и 32 равных буфера, они же
//     — слоты BDL. Драйвер отдает этот регион Ring 3 через
//     DRV_IOCTL_GET_SHARED: программа пишет семплы прямо в кольцо и
//     двигает ctl->sw_pos, а timer_poll (IRQ0, 100 Гц) двигает ctl->hw_pos
//     и подкармливает контроллер, продлевая LVI. Системных вызовов в
//     горячем цикле воспроизведения нет.
//
//  3. Многозадачность:
//     - ioctl-операции выполняются в контексте задачи (CR3 задачи),
//       могут спать (yield_ptr) и сериализуются busy-флагом (cli/sti
//       test-and-set — драйвер исполняется в Ring 0);
//     - timer_poll — строго неблокирующий - чтение SR/CIV/PICB, обновление
//       hw_pos, продление LVI при остановке DMA (DCH). Состояния
//       STOPPED/RUNNING гейтируют его операции;
//     - прерывания устройства не используются (IOC не ставится)

#include "../../include-kernel/bootinfo.h"
#include "../../include-kernel/ports_io.h"
#include "../../include-kernel/lib.h"
#include "../../drivers/include_drivers/drv_format.h"
#include "../../drivers/include_drivers/driver_sound_layer.h"
#include "../../userspace/include/ac97_user.h"

// ---------------- параметры кольца ----------------
#define AC97_NBUF       32                  //буферов в BDL (максимум ICH)
#define AC97_BUF_FRAMES 1024                //кадров (стерео-сэмплов) в буфере
                                            //buf_bytes = frames * channels * 2:
                                            //стерео = 4096, моно = 2048
#define AC97_CTL_BYTES  4096                //control-страница (ctl + BDL)
#define AC97_BDL_OFF    0x100               //BDL внутри control-страницы:
                                            //32 записи x 8 байт = 256 Б.

#define AC97_PAGE_SIZE  4096

// ---------------- NABM (BAR1) — bus master ----------------
#define AC97_PO_BDBAR   0x10    //dword: база BDL
#define AC97_PO_CIV     0x14    //byte:  current index value
#define AC97_PO_LVI     0x15    //byte:  last valid index
#define AC97_PO_SR      0x16    //byte:  status
#define AC97_PO_PICB    0x18    //word:  position in current buffer (сэмплов осталось)
#define AC97_PO_CR      0x1B    //byte:  command
#define AC97_GLOB_CNT   0x2C    //dword: global control
#define AC97_GLOB_STA   0x30    //dword: global status
#define AC97_CAS        0x34    //byte:  codec access semaphore

//биты SR (byte): ro — DCH/CELV, w1c — LVBCI/BCIS/FIFOE
#define SR_DCH          0x01    //DMA halted (доиграл до LVI)
#define SR_CELV         0x02    //current == last valid
#define SR_LVBCI        0x04
#define SR_BCIS         0x08
#define SR_FIFOE        0x10
#define SR_WCLEAR       (SR_LVBCI | SR_BCIS | SR_FIFOE)

//биты CR (byte)
#define CR_RPBM         0x01    //run/pause
#define CR_RR           0x02    //reset register
#define CR_LVBIE        0x04
#define CR_FEIE         0x08
#define CR_IOCE         0x10

//биты GLOB_CNT / GLOB_STA
#define GC_CR           0x02    //cold reset кодека
#define GC_WR           0x04    //warm reset
#define GC_ACLINK       0x08    //AC-link shut off — если BIOS его поставил,
                                //кодек не поднимет ready никогда (должен
                                //очищаться перед cold reset)
#define GC_PCM_246_MASK 0x00300000 //маска многоканальности (ICH4+); держим
#define GS_S0CR         0x100   //primary codec ready (ICH_PCR в Linux,
                                //ICH_GLOB_STA_PCR в FreeBSD)
#define GS_S1CR         0x200   //secondary codec ready
#define GS_S0R1         0x400   //W1C: primary resume
#define GS_S1R1         0x800   //W1C: secondary resume
#define GS_RCS          0x8000  //read completion status (W1C): кодек не
                                //вернул данные в слоты — результат
                                //чтения недостоверный (как проверяют в
                                //Linux snd_intel8x0_codec_read)
#define GS_BCS          0x08000000 //bit clock stopped — диагностика в
                                //diag_val: 1 в GLOB_STA говорит, что линк
                                //выключен/не завелся (кейс CF-18)

//BDL-дескриптор: [addr (dword)] [samples:16 | IOC:15 | BUP:14]
#define BD_IOC          (1u << 31)
#define BD_BUP          (1u << 30)

// ---------------- NAM (BAR0) — кодек ----------------
//Кодек-регистр R доступен словом по адресу NAM + R (так же работает
//драйвер Linux intel8x0 и эмуляция QEMU).
#define AC97_REG_RESET             0x00
#define AC97_REG_MASTER_VOL        0x02
#define AC97_REG_PCM_OUT_VOL       0x18
#define AC97_REG_EACS              0x2A
#define AC97_REG_DAC_RATE          0x2C
#define AC97_REG_VENDOR_ID1        0x7C
#define AC97_REG_VENDOR_ID2        0x7E
#define EACS_VRA                   0x0001

// ---------------- PCI ----------------
#define PCI_CFG_CMD                0x04
#define PCI_CFG_BAR0               0x10
#define PCI_CFG_BAR1               0x14
#define PCI_CFG_IRQ                0x3C
#define PCI_CONFIG_ADDRESS_PORT    0x0CF8
#define PCI_CONFIG_DATA_PORT       0x0CFC
#define PCI_CLASS_AUDIO            0x0401   // Multimedia audio controller
#define PCI_CFG_STS_CMD            0x04     //dword: CMD (мл. слово) + STATUS (ст. слово)
#define PCI_CFG_CAP_PTR            0x34     //byte: указатель на список capabilities
#define PCI_CAP_PM                 0x01     //cap ID: PCI Power Management
#define PMCSR_STATE_MASK           0x0003   //PMCSR bits 1:0: D0..D3
#define PMCSR_PME_EN               0x0100   //PMCSR bit 8: PME enable
#define PMCSR_PME_STS              0x8000   //PMCSR bit 15: PME status (W1C)

#define AC97_DEFAULT_RATE          48000
#define AC97_MIN_RATE              8000
#define AC97_MAX_RATE              48000
//Проба записываемости DAC-частоты: 8192 Гц. Значение вне штатного ряда
//(кодек без VRA всегда отвечает на чтение своим дефолтом 0xBB80 = 48000),
//но внутри допустимого диапазона AC'97, поэтому VRA-кодек его честно
//запомнит и вернет при чтении (так же пробует Linux snd_ac97_determine_rates)
#define AC97_RATE_PROBE            0x2000
//Сколько итераций ждать GS_S0CR после каждой схемы cold reset (одна
//итерация ~ 1 мкс: io_delay = 8 чтений POST-порта).
//Реальному кодеку нужно до сотен мс на самотест (FreeBSD snd_ich ждет 600 мс один раз;
//100000 итераций ~ 0.1-0.8 с и мгновенно в QEMU, где S0CR встает сразу).
//Схем ресета три, суммарно до ~2-3 с на мертвом железе — терпимо на
//загрузке; на живом PCR встает за первые ~250 мс первой попытки
#define AC97_READY_TRIES           100000

typedef struct
{
    //оборудование
    uint8_t  enabled;        //контроллер найден и инициализирован
    uint8_t  vra;            //кодек умеет менять частоту (EACS.VRA)
    uint32_t nam;            //IO-база микшера (BAR0)
    uint32_t nabm;           //IO-база bus master (BAR1)
    uint32_t pci_bdf;        //bus/dev/func найденного контроллера
    uint32_t pci_vid, pci_did;  //vendor/device ID найденного контроллера
                                //(pci_vid нужен для ICH_IGNORE_PCR-логики)
    uint32_t vendor_id1, vendor_id2;
    uint8_t  diag;           //AC97_DIAG_* последнего шага детекта
    uint32_t diag_val;

    //DMA-регион (ctl-блок + кольцо = 1 + NBUF страниц)
    uint8_t  dma_ready;
    void    *dma_va;         //virt (== phys: identity, uncached)
    uint32_t dma_phys;

    //формат потока
    uint32_t rate;
    uint32_t channels;

    //программные позиции (абсолютные, байты)
    volatile uint32_t hw_pos;      //проиграно байт (монотонно)
    uint32_t ring_last;            //последняя локальная позиция в кольце
    uint32_t rings_done;           //полных проходов кольца
    uint32_t armed_bufs;           //сколько буферов залито железу (абс.)
    uint8_t  prev_dch;             //для подсчета underrun-эпизодов

    //высокий уровень (snd layer)
    uint8_t  pcm_open[SND_STREAM_COUNT];
    uint8_t  prepared;

    //сериализация ioctl
    volatile uint8_t busy;

    //рантайм ядра (пришивается sound_layer.c после driver_main)
    void  (*yield_ptr)(void);
    uint32_t (*get_ticks_ptr)(void);
    void *(*dma_alloc_ptr)(uint32_t size, uint32_t *phys_out);
    void  (*dma_free_ptr)(void *virt, uint32_t size);
    const drv_cfg_api_t *cfg_api;   //чтение /config/drivers/ac97.cfg
} ac97_state_t;

//Принудительные ресурсы из /config/drivers/ac97.cfg (ключи force_nam /
//force_nabm). 0 = штатный PCI-скан по классу 0x0401
static uint32_t cfg_force_nam;
static uint32_t cfg_force_nabm;

static ac97_state_t st;
static snd_driver_t snd;
static description_driver_api_t descr_api;

//прототипы вниз нужны snd-ops
static int  ac97_pcm_open(void *priv, uint32_t stream);
static int  ac97_pcm_close(void *priv, uint32_t stream);
static int  ac97_pcm_hw_params(void *priv, uint32_t stream, const snd_pcm_params_t *params);
static int  ac97_pcm_prepare(void *priv, uint32_t stream);
static int  ac97_pcm_trigger(void *priv, uint32_t stream, int cmd);
static uint32_t ac97_pcm_pointer(void *priv, uint32_t stream);
static const snd_pcm_hw_info_t *ac97_pcm_get_hw_info(void *priv, uint32_t stream);
static uint32_t ac97_mixer_get_channels(void *priv);
static int  ac97_mixer_set_volume(void *priv, uint32_t channel, uint8_t left, uint8_t right);
static int  ac97_mixer_get_volume(void *priv, uint32_t channel, uint8_t *left, uint8_t *right);
static int  ac97_mixer_set_mute(void *priv, uint32_t channel, int mute);
static int  ac97_mixer_get_mute(void *priv, uint32_t channel, int *mute);

static const snd_pcm_hw_info_t ac97_hw_info =
{
    .formats       = SND_FMT_S16_LE,
    .rates_mask    = 0,                       //SND_RATE_CONT по rate_min..max
    .rate_min      = AC97_MIN_RATE,
    .rate_max      = AC97_MAX_RATE,
    .channels_min  = 1,
    .channels_max  = 2,
    .period_min    = AC97_BUF_FRAMES,
    .period_max    = AC97_BUF_FRAMES,
    .buffer_min    = AC97_NBUF * AC97_BUF_FRAMES,
    .buffer_max    = AC97_NBUF * AC97_BUF_FRAMES,
    .features      = SND_FEAT_DMA_RING | SND_FEAT_PLAYBACK | SND_FEAT_MIXER,
};

static const snd_pcm_ops_t ac97_pcm_ops =
{
    .version     = SND_LAYER_ABI_VERSION,
    .get_hw_info = ac97_pcm_get_hw_info,
    .open        = ac97_pcm_open,
    .close       = ac97_pcm_close,
    .hw_params   = ac97_pcm_hw_params,
    .prepare     = ac97_pcm_prepare,
    .trigger     = ac97_pcm_trigger,
    .pointer     = ac97_pcm_pointer,
    .transfer    = 0,    //DMA-кольцо, PIO нет
};

static const snd_mixer_ops_t ac97_mixer_ops =
{
    .version      = SND_LAYER_ABI_VERSION,
    .get_channels = ac97_mixer_get_channels,
    .set_volume   = ac97_mixer_set_volume,
    .get_volume   = ac97_mixer_get_volume,
    .set_mute     = ac97_mixer_set_mute,
    .get_mute     = ac97_mixer_get_mute,
    .set_rec_source = 0,
};

//drv_user_api_t определяется ниже (нужны ac97_ioctl/ac97_timer_poll)

//Диагностика детекта
#define AC97_DIAG_OK              SND_DIAG_OK            //железо найдено
#define AC97_DIAG_NO_PCI          SND_DIAG_NO_HW         //нет контроллера класса 0x0401
#define AC97_DIAG_NOT_IO          SND_DIAG_BAD_RESOURCE  //BAR0/BAR1 не IO (diag_val: bar0)
#define AC97_DIAG_CODEC_NOT_READY SND_DIAG_NOT_READY     //линк мертв (BCS) или PCR не встал (diag_val: GLOB_STA | маркер v2)
#define AC97_DIAG_CODEC_PROBE     SND_DIAG_PROBE_FAILED  //проба кодека не прошла (diag_val: ID1)

//Бит 31 в diag_val — маркер диагностики v2
#define AC97_DIAG_V2_MARKER        0x80000000u

// =====================================================================
//  Портовый ввод-вывод PCI (конфигурация — механизм #1)
// =====================================================================

static uint32_t pci_read_dword(uint32_t bus, uint32_t dev, uint32_t func,
                               uint8_t offset)
{
    uint32_t addr = 0x80000000u | (bus << 16) | (dev << 11) | (func << 8) |
                    (offset & 0xFC);
    outl(PCI_CONFIG_ADDRESS_PORT, addr);
    return inl(PCI_CONFIG_DATA_PORT);
}

static void pci_write_dword(uint32_t bus, uint32_t dev, uint32_t func,
                            uint8_t offset, uint32_t value)
{
    uint32_t addr = 0x80000000u | (bus << 16) | (dev << 11) | (func << 8) |
                    (offset & 0xFC);
    outl(PCI_CONFIG_ADDRESS_PORT, addr);
    outl(PCI_CONFIG_DATA_PORT, value);
}

//16-битная запись в конфиг-пространство
static void pci_write_word(uint32_t bus, uint32_t dev, uint32_t func,
                           uint8_t offset, uint16_t value)
{
    uint32_t addr = 0x80000000u | (bus << 16) | (dev << 11) | (func << 8) |
                    (offset & 0xFE);
    outl(PCI_CONFIG_ADDRESS_PORT, addr);
    outw(PCI_CONFIG_DATA_PORT, value);
}

// =====================================================================
// хелперы
// =====================================================================

static void io_delay(void)
{
    //Порт 0x80 — POST-порт - чтение дает паузу ~1 мкс и безвредно
    for (volatile int i = 0; i < 8; i++) inb(0x80);
}

static uint16_t codec_read(uint32_t reg)
{
    //На реальном ICH семафор обязателен и перед чтением NAM:
    //чтение при занятом AC-link возвращает мусор (0/0xFFFF).
    //QEMU CAS игнорирует, поэтому в эмуляторе дефектов нет, на реальном железе vendor ID
    //превращается в "кодека нет".
    //Ждем до ~1 мс (В Linux 100 х 10 мкс, но, я опытным путем подобрал, вроде, и так работает);
    int cas_busy = 0;
    for (int i = 0; i < 200; i++)
    {
        if ((inb(st.nabm + AC97_CAS) & 1) == 0) break;
        cas_busy = 1;
        if (st.yield_ptr) st.yield_ptr();
        else io_delay();
    }
    uint16_t val = inw(st.nam + reg);
    if (cas_busy) inw(st.nam + AC97_REG_RESET);   //сброс зависшего семафора
    //контроллер сообщает, что кодек не вернул данные за отведенные
    //слоты (таймаут чтения) — результат недостоверный.
    //Если RCS — W1C: пишем единицу обратно, чтобы снять, и отдаем вызывающему 0xFFFF (проба
    //vendor ID его отсчитает как "кодека нет")
    if (inl(st.nabm + AC97_GLOB_STA) & GS_RCS)
    {
        outl(st.nabm + AC97_GLOB_STA, GS_RCS);
        val = 0xFFFF;
    }
    return val;
}

//Ждем готовность первичного кодека (GS_S0CR), tries итераций ~1 мкс:
//после cold reset кодеку нужно время на самотест
//(QEMU поднимает S0CR мгновенно, реальный ICH — до сотен мс)
static int ac97_wait_codec_ready(uint32_t tries)
{
    while (tries--)
    {
        if (inl(st.nabm + AC97_GLOB_STA) & GS_S0CR) return 1;
        io_delay();
    }
    return 0;
}

//Cold reset кодека — три схемы, детект пробует их по очереди (первая
//поднявшая AC-link выигрывает, см. ac97_hw_init):
//
//Полярность GC_CR (GLOB_CNT.1, "AC'97 cold reset"): 0 = кодек
//удерживается в ресете, 1 = отпущен и работает.
//Эталон: Linux intel8x0 (assert: write ~ICH_AC97COLD, udelay(10), release: write
//ICH_AC97COLD) и FreeBSD snd_ich ich_init (просто пишет COLD=1 и
//ждет PCR 600 мс).
//Все схемы обязаны заканчиваться COLD=1
//
//style 0 — Linux intel8x0 snd_intel8x0_ich_chip_cold_reset:
//  линк включен (SHUT очищен), импульс COLD >= 10 мкс (datasheet-минимум;
//  прежняя версия держала ~1 мс, но ошибочно снова выключала COLD в
//  конце), затем отпускание. Работает в QEMU и на большинстве реальных ICH;
//style 1 — datasheet-стиль:
//  AC-link сначала выключается (SHUT=1), кодек отпускается при остановленном линке,
//  затем линк включается обратно.
//  Так заводятся машины, где BIOS оставил линк выключенным;
//style 2 — SHUT-тоггл: рестарт линка для кодека, который жив, но
//  контроллер в «лимп-моде» после BIOS.
//Во всех схемах GC_CR/GC_WR снимаются в начале, маска каналов очищается —
//BIOS может оставить их в любом состоянии
static void ac97_cold_reset(int style)
{
    uint32_t gc = inl(st.nabm + AC97_GLOB_CNT) & ~(GC_CR | GC_WR | GC_PCM_246_MASK);
    if (style == 1)
    {
        gc |= GC_ACLINK;                           //линк выключен (COLD=0)
        outl(st.nabm + AC97_GLOB_CNT, gc);
        for (int i = 0; i < 1000; i++) io_delay(); //линк останавливается
        outl(st.nabm + AC97_GLOB_CNT, gc | GC_CR); //отпускаем кодек при мертвом линке
        for (int i = 0; i < 1000; i++) io_delay();
        gc &= ~GC_ACLINK;                          //линк снова включен
        outl(st.nabm + AC97_GLOB_CNT, gc | GC_CR); //и кодек отпущен (COLD=1!)
    }
    else if (style == 2)
    {
        gc |= GC_ACLINK;                           //линк выключен (COLD=0)
        outl(st.nabm + AC97_GLOB_CNT, gc);
        for (int i = 0; i < 1000; i++) io_delay();
        gc &= ~GC_ACLINK;                          //линк снова включен
        outl(st.nabm + AC97_GLOB_CNT, gc | GC_CR); //рестарт + кодек отпущен (COLD=1!)
    }
    else
    {
        gc &= ~GC_ACLINK;                          //линк включен
        outl(st.nabm + AC97_GLOB_CNT, gc);         //COLD=0: импульс ресета начат
        for (int i = 0; i < 10; i++) io_delay();   //импульс >= 10 мкс (datasheet)
        outl(st.nabm + AC97_GLOB_CNT, gc | GC_CR); //COLD=1: отпускаем — тут кодек грузится
        for (int i = 0; i < 1000; i++) io_delay(); //даем начать самотест, не трогая GLOB_CNT
    }
    for (int i = 0; i < 200; i++) io_delay();      //линк заводится
}

static void codec_write(uint32_t reg, uint16_t val)
{
    //На реальном ICH конфигурационный доступ обслуживается CAS;
    //QEMU считает его всегда свободным.
    //Ждем освобождения с ограничением, в контексте ioctl можно спать
    for (int i = 0; i < 200; i++)
    {
        if ((inb(st.nabm + AC97_CAS) & 1) == 0) break;
        if (st.yield_ptr) st.yield_ptr();
        else io_delay();
    }
    outw(st.nam + reg, val);
}

// =====================================================================
//  Сериализация ioctl (cli/sti test-and-set: драйвер — код Ring 0)
// =====================================================================

static int busy_acquire(void)
{
    for (;;)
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
        if (got) return 1;
        if (st.yield_ptr) st.yield_ptr();
        else for (volatile int i = 0; i < 1000; i++);
    }
}

static void busy_release(void)
{
    st.busy = 0;
}

//Переносим рантайм, пришитый ядром в snd_driver_t (sound_layer.c при регистрации),
//в рабочий контекст драйвера. driver_main выполняется до регистрации,
//поэтому там поля st пусты — заполняются лениво при первом ioctl/timer_poll
static void ac97_sync_runtime(void)
{
    if (snd.yield_ptr     && !st.yield_ptr)     st.yield_ptr     = snd.yield_ptr;
    if (snd.get_ticks_ptr && !st.get_ticks_ptr) st.get_ticks_ptr = snd.get_ticks_ptr;
    if (snd.dma_alloc_ptr && !st.dma_alloc_ptr) st.dma_alloc_ptr = snd.dma_alloc_ptr;
    if (snd.dma_free_ptr  && !st.dma_free_ptr)  st.dma_free_ptr  = snd.dma_free_ptr;
    if (snd.cfg_api       && !st.cfg_api)       st.cfg_api       = snd.cfg_api;
}

// =====================================================================
// Геометрия потока
// =====================================================================

static inline uint32_t buf_bytes(void)
{
    return AC97_BUF_FRAMES * st.channels * 2;   //стерео 4096, моно 2048
}

static inline uint32_t ring_bytes(void)
{
    return AC97_NBUF * buf_bytes();
}

static inline volatile ac97_ctl_t *ctl(void)
{
    return (volatile ac97_ctl_t *)st.dma_va;
}

// =====================================================================
//  Инициализация железа. Экрана не касается: причину любого отказа печатает ядро
//(use_drivers.c, load_screen_add_string по SND_DIAG_*)
// =====================================================================

//Чтение /config/drivers/ac97.cfg (механизм конфигов драйверов; файла
//может не быть — тогда сработает автодетект по классу 0x0401).
//Ключи секции {main}:
//  force_nam=0xXXXX  — IO-база микшера (BAR0), PCI-скан пропускается;
//  force_nabm=0xXXXX — IO-база bus master (BAR1), PCI-скан пропускается.
//Оба ключа заданы — скан не выполняется (для машин, где class-scan
//находит не ту функцию либо контроллер спрятан от конфиг-пространства).
//Формат файла — тот же, что у /config/drivers/sb16.cfg
static void ac97_read_config(void)
{
    if (!st.cfg_api) return;                    //старое ядро без cfg_api
    cfg_file_t *cfg = st.cfg_api->open("/config/drivers/ac97.cfg",
                                       FS_OPEN_READ, true);
    if (!cfg) return;                           //файла нет — автодетект
    cfg_force_nam  = st.cfg_api->read_hex(cfg, "main", "force_nam",  0);
    cfg_force_nabm = st.cfg_api->read_hex(cfg, "main", "force_nabm", 0);
    st.cfg_api->close(cfg);
}

//Перевод аудио-функции PCI в D0 через PM capability.
//Ноутбучный BIOS (в т.ч. CF-18) может оставить контроллер в D3hot,
//тогда AC-link не тактируется (GLOB_STA.BCS=1) и кодек не отвечает —
//ни один cold reset не помогает.
//Linux/FreeBSD перед инициализацией всегда делают pci_set_power_state(D0);
//у AC97 в QEMU PM capability нет — функция тихо уходит.
//Из D0 не выходим (переводим только если реально стоял D1..D3 или взведен PME_En)
static void ac97_pci_power_d0(void)
{
    if (!st.pci_bdf) return;                    //force-режим: BDF неизвестен
    uint32_t bus  = (st.pci_bdf >> 16) & 0xFF;
    uint32_t dev  = (st.pci_bdf >> 8) & 0xFF;
    uint32_t func = st.pci_bdf & 0xFF;

    //список capabilities присутствует? (Status.cap_list, бит 4 старшего слова dword 0x04)
    if (((pci_read_dword(bus, dev, func, PCI_CFG_STS_CMD) >> 16) & 0x0010) == 0)
        return;

    uint8_t cap = pci_read_dword(bus, dev, func, PCI_CFG_CAP_PTR) & 0xFF;
    for (int i = 0; i < 48 && cap; i++)
    {
        uint32_t hdr = pci_read_dword(bus, dev, func, cap);
        if ((hdr & 0xFF) == PCI_CAP_PM)
        {
            uint32_t pmcsr = pci_read_dword(bus, dev, func, cap + 4) & 0xFFFF;
            if ((pmcsr & PMCSR_STATE_MASK) != 0 || (pmcsr & PMCSR_PME_EN))
            {
                pmcsr &= ~(uint32_t)PMCSR_STATE_MASK;   //D0
                pmcsr &= ~(uint32_t)PMCSR_PME_EN;       //PME выключаем
                pmcsr |= PMCSR_PME_STS;                 //W1C: снять PME-статус
                pci_write_word(bus, dev, func, cap + 4, (uint16_t)pmcsr);
                //PCI PM spec: переход в D0 до 10 мкс; даем ~10-80 мс,
                //за это время поднимаются и контроллер, и питание кодека
                for (int k = 0; k < 10000; k++) io_delay();
            }
            return;
        }
        cap = (hdr >> 8) & 0xFF;                //next pointer
    }
}

static void ac97_hw_init(void)
{
    //0. Принудительные порты из конфига (force_nam + force_nabm):
    //PCI-скан пропускаем. Иначе — штатный поиск по классу 0x0401
    //(QEMU: 8086:2415 ICH0, CF-18: 8086:266E ICH6M, прочие ICHx — все одного класса)
    if (cfg_force_nam && cfg_force_nabm)
    {
        st.nam    = cfg_force_nam & 0xFFFFFFFCu;
        st.nabm   = cfg_force_nabm & 0xFFFFFFFCu;
        st.pci_bdf = 0;
        st.pci_vid = 0x8086;      //форс-режим: считаем контроллер Intel ICH
        st.pci_did = 0;
    }
    else
    {
        //1. Поиск PCI-контроллера класса 0x0401
        uint32_t found = 0;
        for (uint32_t bus = 0; bus < 256 && !found; bus++)
        {
            for (uint32_t dev = 0; dev < 32 && !found; dev++)
            {
                for (uint32_t func = 0; func < 8 && !found; func++)
                {
                    uint32_t id = pci_read_dword(bus, dev, func, 0x00);
                    if ((id & 0xFFFF) == 0xFFFF || (id & 0xFFFF) == 0x0000)
                    {
                        if (func == 0) break;   //пустой слот, функций нет
                        continue;
                    }
                    uint32_t rev_class = pci_read_dword(bus, dev, func, 0x08);
                    if ((rev_class >> 16) == PCI_CLASS_AUDIO)
                    {
                        st.pci_bdf = (bus << 16) | (dev << 8) | func;
                        st.pci_vid = id & 0xFFFF;
                        st.pci_did = id >> 16;
                        found = 1;
                    }
                }
            }
        }

        if (!found)
        {
            st.enabled = 0;
            st.diag = AC97_DIAG_NO_PCI;
            st.diag_val = 0;
            return;   //причину напечатает use_drivers.c (SND_DIAG_NO_HW)
        }

        uint32_t bus = (st.pci_bdf >> 16) & 0xFF;
        uint32_t dev = (st.pci_bdf >> 8) & 0xFF;
        uint32_t func = st.pci_bdf & 0xFF;

        //2. BAR0 (NAM) / BAR1 (NABM) — должны быть IO-пространства
        uint32_t bar0 = pci_read_dword(bus, dev, func, PCI_CFG_BAR0);
        uint32_t bar1 = pci_read_dword(bus, dev, func, PCI_CFG_BAR1);
        if ((bar0 & 1) == 0 || (bar1 & 1) == 0)
        {
            st.enabled = 0;
            st.diag = AC97_DIAG_NOT_IO;
            st.diag_val = bar0;
            return;
        }
        st.nam  = bar0 & 0xFFFFFFFCu;
        st.nabm = bar1 & 0xFFFFFFFCu;

        //3. Включаем IO-доступ и bus master
        uint32_t cmd = pci_read_dword(bus, dev, func, PCI_CFG_CMD);
        cmd |= 0x0005;                       //IO space + bus master
        pci_write_dword(bus, dev, func, PCI_CFG_CMD, cmd);
    }

    //3a. Перевод функции PCI в D0 — до холодного ресета
    ac97_pci_power_d0();

    //4. Cold reset + ожидание готовности первичного кодека (GS_S0CR).
    //Три схемы ресета по очереди (см. ac97_cold_reset) - линк, поднятый
    //любой из них, дальше равнозначен
    int ready = 0;
    int link_dead = 1;
    for (int attempt = 0; attempt < 3 && !ready; attempt++)
    {
        ac97_cold_reset(attempt);
        ready = ac97_wait_codec_ready(AC97_READY_TRIES);
        link_dead = (inl(st.nabm + AC97_GLOB_STA) & GS_BCS) != 0;
    }

    if (!ready)
    {
        st.diag = AC97_DIAG_CODEC_NOT_READY;
        st.diag_val = inl(st.nabm + AC97_GLOB_STA) | AC97_DIAG_V2_MARKER;
        if (link_dead)
        {
            //Бит-клок не завелся ни одной схемой ресета, кодек физически не может ответить (нет клока — нет слотов AC-link)
            return;
        }
        //Линк жив (BCS=0), но PCR молчит.
        //Для Intel-контроллера не считаем машину мертвой, решает проба vendor ID ниже.
        //Для не-Intel (SiS/NVIDIA/AMD), как говорит интернет, PCR надежен — отказываем
        if (st.pci_vid != 0x8086) return;
    }

    //5. Проба кодека, vendor ID. 0xFFFF/0 — кодека нет либо чтение попало
    //на занятый AC-link;
    //после готовности (или в режиме IGNORE_PCR) пробуем несколько раз
    for (int attempt = 0; attempt < 5; attempt++)
    {
        st.vendor_id1 = codec_read(AC97_REG_VENDOR_ID1);
        st.vendor_id2 = codec_read(AC97_REG_VENDOR_ID2);
        if (st.vendor_id1 != 0xFFFF && st.vendor_id1 != 0 &&
            st.vendor_id2 != 0xFFFF && st.vendor_id2 != 0) break;
        for (int i = 0; i < 500; i++) io_delay();
    }
    if (st.vendor_id1 == 0xFFFF || st.vendor_id1 == 0 ||
        st.vendor_id2 == 0xFFFF || st.vendor_id2 == 0)
    {
        st.enabled = 0;
        //Ready был (или линк жив в режиме IGNORE_PCR), но кодек не ответил — PROBE.
        //NOT_READY здесь уже не бывает
        //линк, мертвый по BCS, отсеян выше (шаг 4) — дубли исключены
        st.diag = AC97_DIAG_CODEC_PROBE;
        st.diag_val = (st.vendor_id1 << 16) | st.vendor_id2 |
                      AC97_DIAG_V2_MARKER;
        return;
    }

    //6. Громкость: Master и PCM на максимум (0 = 0 dB, без мьюта)
    codec_write(AC97_REG_MASTER_VOL,  0x0000);
    codec_write(AC97_REG_PCM_OUT_VOL, 0x0000);

    //7. Variable rate: если поддерживается — включаем VRA и ставим 48 кГц.
    //Биту EACS.VRA верим не на слово, а проверяем делом: часть SigmaTel
    //(STAC9708/11 и родня) бит VRA выставляет, а частоту не меняет; младшие
    //STAC97xx (в т.ч. STAC9750/51 — CF-18) VRA не имеют вовсе и фиксированы
    //на 48 кГц. Проба записываемости рег. 2C: если пробное значение не
    //читается обратно — st.vra=0, и SND_UOP_SET_PARAMS будет честно
    //отклонять чужую частоту (DRV_ERR_UNSUPPORTED); Ring 3 в этом случае
    //берет фактическую из ctl->rate (так уже делают beep и modplay)
    uint16_t eacs = codec_read(AC97_REG_EACS);
    st.vra = (eacs & EACS_VRA) ? 1 : 0;
    if (st.vra)
    {
        codec_write(AC97_REG_EACS, eacs | EACS_VRA);
        codec_write(AC97_REG_DAC_RATE, AC97_RATE_PROBE);
        if (codec_read(AC97_REG_DAC_RATE) != AC97_RATE_PROBE)
        {
            //разово перепробуем: чтение NAM могло попасть на занятый линк
            codec_write(AC97_REG_DAC_RATE, AC97_RATE_PROBE);
            if (codec_read(AC97_REG_DAC_RATE) != AC97_RATE_PROBE) st.vra = 0;
        }
        codec_write(AC97_REG_DAC_RATE, AC97_DEFAULT_RATE);
    }
    st.rate = AC97_DEFAULT_RATE;
    st.channels = 2;

    //8. Сброс bus-master канала воспроизведения (CR.RR) и очистка статуса
    outb(st.nabm + AC97_PO_CR, CR_RR);
    for (int i = 0; i < 20; i++) io_delay();
    outb(st.nabm + AC97_PO_CR, 0);
    outb(st.nabm + AC97_PO_SR, SR_WCLEAR);

    st.diag = AC97_DIAG_OK;
    st.enabled = 1;
    //Итог останется в логе загрузки - use_drivers.c выведет
    //longname ("Intel ICH AC'97 codec XXXX:XXXX (DMA ring)") через
    //load_screen_add_string()
}

// =====================================================================
// DMA-регион и BDL (выделяются лениво на первом prepare — к тому моменту sound_layer.c
// уже пришивает dma_alloc_ptr)
// =====================================================================
static int ac97_dma_init(void)
{
    if (st.dma_ready) return 0;
    if (!st.dma_alloc_ptr) return DRV_ERR_GENERIC;

    uint32_t total = AC97_CTL_BYTES + ring_bytes();
    uint32_t phys = 0;
    void *va = st.dma_alloc_ptr(total, &phys);
    if (!va) return DRV_ERR_NOMEM;

    st.dma_va = va;
    st.dma_phys = phys;
    st.dma_ready = 1;

    volatile ac97_ctl_t *c = ctl();
    memset((void *)c, 0, AC97_CTL_BYTES);
    c->magic      = AC97_CTL_MAGIC;
    c->abi        = AC97_CTL_ABI;
    c->enabled    = st.enabled;
    c->rate       = st.rate;
    c->channels   = st.channels;
    c->format     = SND_FMT_S16_LE;
    c->ring_off   = AC97_CTL_BYTES;
    c->ring_bytes = ring_bytes();
    c->buf_bytes  = buf_bytes();
    c->nbufs      = AC97_NBUF;
    c->features   = SND_FEAT_DMA_RING | SND_FEAT_PLAYBACK | SND_FEAT_MIXER;
    c->state      = AC97_ST_STOPPED;

    //BDL — внутри control-страницы (offset 0x100), кольцо семплов — со
    //следующей страницы (offset 4096): Ring 3 пишет только в кольцо
    volatile uint32_t *bdl = (volatile uint32_t *)(st.dma_va + AC97_BDL_OFF);
    for (uint32_t k = 0; k < AC97_NBUF; k++)
    {
        bdl[k * 2 + 0] = st.dma_phys + AC97_CTL_BYTES + k * buf_bytes();
        bdl[k * 2 + 1] = buf_bytes() / 2;   //число 16-битных сэмплов, без IOC
    }

    return 0;
}

// =====================================================================
//  Управление потоком
// =====================================================================

static int ac97_reset_stream_counters(void)
{
    volatile ac97_ctl_t *c = ctl();
    st.hw_pos      = 0;
    st.ring_last   = 0;
    st.rings_done  = 0;
    st.armed_bufs  = 0;
    st.prev_dch    = 0;
    c->sw_pos    = 0;
    c->hw_pos    = 0;
    c->underruns = 0;
    c->overruns  = 0;
    c->state     = AC97_ST_STOPPED;
    return 0;
}

static int ac97_do_prepare(void)
{
    if (!st.enabled) return DRV_ERR_STATE;
    int rc = ac97_dma_init();
    if (rc) return rc;

    //BDLctl_len пересчитываем (число каналов могло смениться),
    //программные счетчики — в ноль, DMA стопится
    volatile uint32_t *bdl = (volatile uint32_t *)(st.dma_va + AC97_BDL_OFF);
    for (uint32_t k = 0; k < AC97_NBUF; k++)
    {
        bdl[k * 2 + 0] = st.dma_phys + AC97_CTL_BYTES + k * buf_bytes();
        bdl[k * 2 + 1] = buf_bytes() / 2;
    }

    outb(st.nabm + AC97_PO_CR, 0);              //стоп + сброс указателей HW
    outl(st.nabm + AC97_PO_BDBAR, st.dma_phys + AC97_BDL_OFF);
    outb(st.nabm + AC97_PO_SR, SR_WCLEAR);
    ac97_reset_stream_counters();
    st.prepared = 1;
    return 0;
}

static int ac97_do_start(void)
{
    if (!st.enabled || !st.prepared) return DRV_ERR_STATE;
    volatile ac97_ctl_t *c = ctl();

    uint32_t sw = c->sw_pos;
    if (sw < buf_bytes()) return DRV_ERR_STATE;   //нужен хотя бы один буфер данных

    //Заливаем все готовые буферы, максимум на кольцо вперед
    uint32_t complete = sw / buf_bytes();
    if (complete > AC97_NBUF) complete = AC97_NBUF;
    st.armed_bufs = complete;

    outb(st.nabm + AC97_PO_LVI, (st.armed_bufs - 1) & (AC97_NBUF - 1));
    outb(st.nabm + AC97_PO_SR, SR_WCLEAR);
    outb(st.nabm + AC97_PO_CR, CR_RPBM);
    c->state = AC97_ST_RUNNING;
    return 0;
}

static int ac97_do_stop(void)
{
    if (!st.enabled || !st.prepared) return DRV_ERR_STATE;
    volatile ac97_ctl_t *c = ctl();
    c->state = AC97_ST_STOPPED;                 //сначала гейтируем timer_poll
    outb(st.nabm + AC97_PO_CR, 0);              //RPBM=0 -> DMA halt
    outb(st.nabm + AC97_PO_SR, SR_WCLEAR);
    return 0;
}

static int ac97_do_set_params(const ac97_params_t *p)
{
    if (!st.enabled) return DRV_ERR_STATE;
    if (ctl()->state != AC97_ST_STOPPED) return DRV_ERR_BUSY;
    if (!p) return DRV_ERR_BADARG;
    if (p->format != SND_FMT_S16_LE) return DRV_ERR_UNSUPPORTED;
    if (p->channels != 1 && p->channels != 2) return DRV_ERR_UNSUPPORTED;
    if (p->rate < AC97_MIN_RATE || p->rate > AC97_MAX_RATE)
        return DRV_ERR_UNSUPPORTED;

    if (p->rate != st.rate)
    {
        if (!st.vra) return DRV_ERR_UNSUPPORTED;   //кодек фиксирован на 48 кГц
        codec_write(AC97_REG_EACS,
                    codec_read(AC97_REG_EACS) | EACS_VRA);
        codec_write(AC97_REG_DAC_RATE, (uint16_t)p->rate);
        st.rate = p->rate;
    }
    st.channels = p->channels;

    volatile ac97_ctl_t *c = ctl();
    c->rate = st.rate;
    c->channels = st.channels;
    c->format = SND_FMT_S16_LE;
    return 0;
}

// =====================================================================
//  Микшер
// =====================================================================

//0..100 -> кодек-аттенюация (левый/правый байты в одном слове)
static uint16_t vol_to_codec(uint32_t reg, uint8_t left, uint8_t right)
{
    uint32_t mask = (reg == AC97_REG_MASTER_VOL) ? 0x3F : 0x1F;
    uint32_t l = (100 - left) * mask / 100;
    uint32_t r = (100 - right) * mask / 100;
    return (uint16_t)((l << 8) | r);
}

static void codec_to_vol(uint32_t reg, uint16_t val, uint8_t *left, uint8_t *right)
{
    uint32_t mask = (reg == AC97_REG_MASTER_VOL) ? 0x3F : 0x1F;
    uint32_t l = mask - ((val >> 8) & mask);
    uint32_t r = mask - (val & mask);
    *left  = (uint8_t)(l * 100 / mask);
    *right = (uint8_t)(r * 100 / mask);
}

static int ac97_do_set_volume(const ac97_volume_t *v)
{
    if (!v) return DRV_ERR_BADARG;
    if (v->left > 100 || v->right > 100) return DRV_ERR_BADARG;
    if (v->channel == SND_MIX_CH_MASTER)
        codec_write(AC97_REG_MASTER_VOL, vol_to_codec(AC97_REG_MASTER_VOL, v->left, v->right));
    else if (v->channel == SND_MIX_CH_PCM)
        codec_write(AC97_REG_PCM_OUT_VOL, vol_to_codec(AC97_REG_PCM_OUT_VOL, v->left, v->right));
    else
        return DRV_ERR_UNSUPPORTED;
    return 0;
}

static int ac97_do_get_volume(ac97_volume_t *v)
{
    if (!v) return DRV_ERR_BADARG;
    if (v->channel == SND_MIX_CH_MASTER)
        codec_to_vol(AC97_REG_MASTER_VOL, codec_read(AC97_REG_MASTER_VOL), &v->left, &v->right);
    else if (v->channel == SND_MIX_CH_PCM)
        codec_to_vol(AC97_REG_PCM_OUT_VOL, codec_read(AC97_REG_PCM_OUT_VOL), &v->left, &v->right);
    else
        return DRV_ERR_UNSUPPORTED;
    return 0;
}

static int ac97_do_set_mute(uint32_t channel, int mute)
{
    uint32_t reg = (channel == SND_MIX_CH_MASTER) ? AC97_REG_MASTER_VOL
                 : (channel == SND_MIX_CH_PCM)    ? AC97_REG_PCM_OUT_VOL : 0;
    if (!reg) return DRV_ERR_UNSUPPORTED;
    uint16_t val = codec_read(reg);
    if (mute) val |= 0x8000;
    else      val &= 0x7FFF;
    codec_write(reg, val);
    return 0;
}

static int ac97_do_get_mute(uint32_t channel, int *mute)
{
    uint32_t reg = (channel == SND_MIX_CH_MASTER) ? AC97_REG_MASTER_VOL
                 : (channel == SND_MIX_CH_PCM)    ? AC97_REG_PCM_OUT_VOL : 0;
    if (!reg || !mute) return DRV_ERR_BADARG;
    *mute = (codec_read(reg) & 0x8000) ? 1 : 0;
    return 0;
}

// =====================================================================
//  timer_poll (IRQ0, 100 Гц) — неблокирующее обслуживание потока
// =====================================================================

static void ac97_timer_poll(void *priv)
{
    (void)priv;
    if (!st.enabled || !st.dma_ready) return;
    ac97_sync_runtime();
    volatile ac97_ctl_t *c = ctl();

    uint8_t running = (c->state == AC97_ST_RUNNING);
    if (!running) return;

    uint8_t  sr   = inb(st.nabm + AC97_PO_SR);
    uint32_t civ  = inb(st.nabm + AC97_PO_CIV);
    uint32_t picb = inw(st.nabm + AC97_PO_PICB);
    //очистка W1C-битов статуса (без IOC/LVBIE они не должны ставиться,
    //но на реальном железе подстраховка не мешает)
    if (sr & SR_WCLEAR) outb(st.nabm + AC97_PO_SR, sr & SR_WCLEAR);

    if (sr & SR_DCH)
    {
        //DMA доиграл до LVI и стоит: все залитые буферы проиграны.
        //Позиция = armed_bufs полностью
        uint32_t played = st.armed_bufs * buf_bytes();
        st.hw_pos = played;
        c->hw_pos = played;
        //синхронизируем локальный указатель кольца под будущий wrap-детект
        st.rings_done = played / ring_bytes();
        st.ring_last  = played % ring_bytes();

        if (!st.prev_dch) c->underruns++;
        st.prev_dch = 1;
    }
    else
    {
        st.prev_dch = 0;

        //DMA идет: позиция в кольце из CIV/PICB, абсолютная — с учетом проходов
        uint32_t in_buf = buf_bytes() - picb * 2; //picb — сэмплов (16 бит) осталось
        uint32_t ring_pos = civ * buf_bytes() + in_buf;
        if (ring_pos < st.ring_last &&
            (st.ring_last - ring_pos) > ring_bytes() / 2)
            st.rings_done++;                      //кольцо замкнулось
        st.ring_last = ring_pos;

        uint32_t played = st.rings_done * ring_bytes() + ring_pos;
        if ((int32_t)(played - st.hw_pos) >= 0)   //монотонность от гонки с DCH-веткой
            st.hw_pos = played;
        c->hw_pos = st.hw_pos;
    }

    //Подкармливаем контроллер свежими буферами и в останове, и на ходу.
    //Расширение LVI на бегущем DMA легально и убирает микропаузу на границе:
    //без этого DMA каждый раз доигрывал до LVI, останавливался и ждал опроса
    uint32_t sw = c->sw_pos;
    uint32_t complete = sw / buf_bytes();
    uint32_t in_hw = st.armed_bufs - (st.hw_pos / buf_bytes());
    uint32_t n = (complete > st.armed_bufs) ? (complete - st.armed_bufs) : 0;
    uint32_t room = AC97_NBUF - in_hw;            //не заливать дальше кольца
    if (n > room) { n = room; c->overruns++; }
    if (n > 0)
    {
        st.armed_bufs += n;
        //на ходу запись LVI продлевает поток; в DCH при RPBM=1 — возобновляет
        outb(st.nabm + AC97_PO_LVI, (st.armed_bufs - 1) & (AC97_NBUF - 1));
    }
}

// =====================================================================
//  Ring 3 ioctl
// =====================================================================

static int ac97_ioctl(void *user_priv, uint32_t op, void *uarg, uint32_t uarg_size)
{
    (void)user_priv;
    ac97_sync_runtime();
    volatile ac97_ctl_t *c = st.dma_ready ? ctl() : 0;

    switch (op)
    {
    case DRV_IOCTL_GET_SHARED:
        //Менеджер (drv_user.c) отобразит этот регион в задачу
        if (!st.enabled) return DRV_ERR_STATE;
        if (!st.dma_ready)
        {
            if (busy_acquire())
            {
                int rc = ac97_dma_init();
                busy_release();
                if (rc) return rc;
            }
            else return DRV_ERR_BUSY;
        }
        if (!uarg || uarg_size < sizeof(drv_shared_map_t)) return DRV_ERR_BADARG;
        {
            drv_shared_map_t *m = (drv_shared_map_t *)uarg;
            m->phys    = st.dma_phys;
            m->size    = AC97_CTL_BYTES + ring_bytes();
            m->flags   = DRV_SHARED_UC;       //DMA-память: uncached-алиас
            m->user_va = 0;                   //заполнит менеджер
        }
        return 0;

    //---------------- универсальные звуковые оп-коды (SND_UOP_*) -------
    //Делаютя по общему шаблону для всех DESCR_SOUND_DRIVER (см. uaudio.h);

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
        *(snd_pcm_hw_info_t *)uarg = ac97_hw_info;
        return 0;

    case SND_UOP_SET_PARAMS:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            int rc = ac97_do_set_params((snd_uparams_t *)uarg);
            busy_release();
            return rc;
        }

    case SND_UOP_PREPARE:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            int rc = ac97_do_prepare();
            busy_release();
            return rc;
        }

    case SND_UOP_START:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            int rc = ac97_do_start();
            busy_release();
            return rc;
        }

    case SND_UOP_STOP:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            int rc = ac97_do_stop();
            busy_release();
            return rc;
        }

    case SND_UOP_SET_VOLUME:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            int rc = ac97_do_set_volume((snd_uvolume_t *)uarg);
            busy_release();
            return rc;
        }

    case SND_UOP_GET_VOLUME:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            int rc = ac97_do_get_volume((snd_uvolume_t *)uarg);
            busy_release();
            return rc;
        }

    case SND_UOP_SET_MUTE:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            snd_umute_t *p = (snd_umute_t *)uarg;
            int rc = p && uarg_size >= sizeof(snd_umute_t)
                     ? ac97_do_set_mute(p->channel, (int)p->mute)
                     : DRV_ERR_BADARG;
            busy_release();
            return rc;
        }

    case SND_UOP_GET_MUTE:
        if (!busy_acquire()) return DRV_ERR_BUSY;
        {
            snd_umute_t *p = (snd_umute_t *)uarg;
            int rc = p && uarg_size >= sizeof(snd_umute_t)
                     ? ac97_do_get_mute(p->channel, (int *)&p->mute)
                     : DRV_ERR_BADARG;
            busy_release();
            return rc;
        }

    //---------------- приватный оп-код (база 0x110) --------------------

    case AC97_OP_GET_INFO:
        if (!uarg || uarg_size < sizeof(ac97_info_t)) return DRV_ERR_BADARG;
        {
            ac97_info_t *i = (ac97_info_t *)uarg;
            i->abi        = AC97_CTL_ABI;
            i->enabled    = st.enabled;
            i->vendor_id1 = st.vendor_id1;
            i->vendor_id2 = st.vendor_id2;
            i->vra        = st.vra;
            i->rate       = st.rate;
            i->state      = c ? c->state : AC97_ST_STOPPED;
            i->underruns  = c ? c->underruns : 0;
            i->hw_pos     = st.hw_pos;
            i->pci_bdf    = st.pci_bdf;
        }
        return 0;

    default:
        return DRV_ERR_BADARG;
    }
}

static drv_user_api_t ac97_user_api =
{
    .version    = DRV_USER_ABI_VERSION,
    .flags      = DRV_UF_IOCTL | DRV_UF_MMAP | DRV_UF_TIMER,
    .user_priv  = &st,
    .ioctl      = ac97_ioctl,
    .timer_poll = ac97_timer_poll,
};

// =====================================================================
//  snd-операции (высокоуровневый слой sound_layer.c;
//  клиенты из ядра пока отсутствуют, но слой должен работать при любом пути регистрации)
// =====================================================================

static int ac97_pcm_open(void *priv, uint32_t stream)
{
    ac97_state_t *s = priv;
    if (stream >= SND_STREAM_COUNT) return SND_ERR_BADARG;
    if (stream == SND_STREAM_CAPTURE) return SND_ERR_UNSUPPORTED;   //v1: только playback
    if (!s->enabled) return SND_ERR_NODEV;
    s->pcm_open[stream] = 1;
    return SND_OK;
}

static int ac97_pcm_close(void *priv, uint32_t stream)
{
    ac97_state_t *s = priv;
    if (stream >= SND_STREAM_COUNT) return SND_ERR_BADARG;
    if (s->pcm_open[stream] && s->enabled && s->prepared)
        ac97_do_stop();
    s->pcm_open[stream] = 0;
    return SND_OK;
}

static const snd_pcm_hw_info_t *ac97_pcm_get_hw_info(void *priv, uint32_t stream)
{
    (void)priv; (void)stream;
    return &ac97_hw_info;
}

static int ac97_pcm_hw_params(void *priv, uint32_t stream, const snd_pcm_params_t *params)
{
    (void)stream;
    ac97_state_t *s = priv;
    if (!params) return SND_ERR_BADARG;
    if (!busy_acquire()) return SND_ERR_BUSY;
    ac97_params_t p;
    p.rate = params->rate;
    p.channels = params->channels;
    p.format = params->format;
    int rc = ac97_do_set_params(&p);
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int ac97_pcm_prepare(void *priv, uint32_t stream)
{
    (void)stream;
    ac97_state_t *s = priv;
    if (!busy_acquire()) return SND_ERR_BUSY;
    int rc = ac97_do_prepare();
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int ac97_pcm_trigger(void *priv, uint32_t stream, int cmd)
{
    (void)stream;
    ac97_state_t *s = priv;
    if (!busy_acquire()) return SND_ERR_BUSY;
    int rc;
    switch (cmd)
    {
    case SND_TRIGGER_START:
    case SND_TRIGGER_RESUME:
        rc = ac97_do_start();
        break;
    case SND_TRIGGER_STOP:
    case SND_TRIGGER_PAUSE:
        rc = ac97_do_stop();
        break;
    default:
        rc = SND_ERR_BADARG;
    }
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static uint32_t ac97_pcm_pointer(void *priv, uint32_t stream)
{
    (void)stream;
    ac97_state_t *s = priv;
    if (!s->enabled || !s->dma_ready) return 0xFFFFFFFFu;
    return s->hw_pos % ring_bytes();
}

static uint32_t ac97_mixer_get_channels(void *priv)
{
    (void)priv;
    return SND_MIX_CH_MASTER | SND_MIX_CH_PCM;
}

static int ac97_mixer_set_volume(void *priv, uint32_t channel, uint8_t left, uint8_t right)
{
    (void)priv;
    if (!busy_acquire()) return SND_ERR_BUSY;
    ac97_volume_t v = { channel, left, right };
    int rc = ac97_do_set_volume(&v);
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int ac97_mixer_get_volume(void *priv, uint32_t channel, uint8_t *left, uint8_t *right)
{
    (void)priv;
    if (!busy_acquire()) return SND_ERR_BUSY;
    ac97_volume_t v; v.channel = channel;
    int rc = ac97_do_get_volume(&v);
    busy_release();
    if (rc == 0) { *left = v.left; *right = v.right; }
    return (rc == 0) ? SND_OK : rc;
}

static int ac97_mixer_set_mute(void *priv, uint32_t channel, int mute)
{
    (void)priv;
    if (!busy_acquire()) return SND_ERR_BUSY;
    int rc = ac97_do_set_mute(channel, mute);
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

static int ac97_mixer_get_mute(void *priv, uint32_t channel, int *mute)
{
    (void)priv;
    if (!busy_acquire()) return SND_ERR_BUSY;
    int rc = ac97_do_get_mute(channel, mute);
    busy_release();
    return (rc == 0) ? SND_OK : rc;
}

// =====================================================================
//  late_init: детект железа с уже пришитым рантаймом ядра.
//  sound_layer_register_driver() вызывает его после snd_inject_runtime
//  (yield/DMA/cfg_api доступны) и до решения о реестре/активации
// =====================================================================

//Дописать к snd.longname не больше, чем влезает
static void ln_cat(const char *s)
{
    uint32_t n = 0;
    while (n < sizeof(snd.longname) - 1 && snd.longname[n]) n++;
    while (*s && n < sizeof(snd.longname) - 1) snd.longname[n++] = *s++;
    snd.longname[n] = 0;
}

static void ac97_build_longname(void)
{
    char v[12];
    strcpy(snd.longname, "Intel ICH AC'97 codec ");
    uitoa(st.vendor_id1, v, 16); ln_cat(v);
    ln_cat(":");
    uitoa(st.vendor_id2, v, 16); ln_cat(v);
    ln_cat(" (DMA ring)");
}

static void ac97_build_diag_longname(void)
{
    switch (st.diag)
    {
    case AC97_DIAG_NO_PCI:
        strcpy(snd.longname, "Intel ICH AC'97 (no PCI controller)"); break;
    case AC97_DIAG_NOT_IO:
        strcpy(snd.longname, "Intel ICH AC'97 (BARs are not IO)"); break;
    case AC97_DIAG_CODEC_NOT_READY:
        strcpy(snd.longname, "Intel ICH AC'97 (codec not ready)"); break;
    case AC97_DIAG_CODEC_PROBE:
        strcpy(snd.longname, "Intel ICH AC'97 (codec probe failed)"); break;
    default:
        strcpy(snd.longname, "Intel ICH AC'97 (detect failed)"); break;
    }
}

static int ac97_late_init(void *priv)
{
    (void)priv;
    ac97_sync_runtime();

    //Чтение конфига (/config/drivers/ac97.cfg через cfg_api):
    //опционально задаем принудительные порты force_nam/force_nabm.
    //Потом детект
    ac97_read_config();
    ac97_hw_init();

    if (st.enabled)
    {
        ac97_build_longname();
        snd.pcm   = &ac97_pcm_ops;
        snd.mixer = &ac97_mixer_ops;
        snd.debug1 = SND_DIAG_OK;
        snd.debug2 = 0;
    }
    else
    {
        ac97_build_diag_longname();
        snd.pcm   = 0;
        snd.mixer = 0;
        snd.debug1 = st.diag;      //SND_DIAG_* - его потом use_drivers расшифрует на экране
        snd.debug2 = st.diag_val;
    }
    //Драйвер с user_api регистрируется в менеджере и без железа:
    //Ring 3 может открыть "ac97" и спросить AC97_OP_GET_INFO (увидит enabled=0)
    return 0;
}

// =====================================================================
//  Точка входа драйвера
// =====================================================================

void driver_main(struct boot_info *boot)
{
    (void)boot;
    memset(&st, 0, sizeof(st));
    memset(&snd, 0, sizeof(snd));
    memset(&descr_api, 0, sizeof(descr_api));

    //Железо здесь не трогаем: driver_main выполняется до пришивки рантайма ядра
    //(printf/yield/DMA) — потому детект и вся диагностика переехали в late_init.
    //DMA-регион выделяется лениво на первом prepare (как floppy_ensure_init у block_driver)

    //snd_driver_t для sound_layer.c
    snd.version  = SND_LAYER_ABI_VERSION;
    strcpy(snd.name, "ac97");
    strcpy(snd.longname, "Intel ICH AC'97 (detect pending)");
    snd.flags    = SND_FEAT_DMA_RING | SND_FEAT_PLAYBACK | SND_FEAT_MIXER;
    snd.priority = 10;
    snd.priv     = &st;
    snd.user_api = &ac97_user_api;
    snd.late_init = ac97_late_init;

    //pcm/mixer остаются NULL до late_init; debug1 = SND_DIAG_NO_HW:
    //если late_init по какой-то причине не вызовут, драйвер не станет активным
    snd.debug1 = SND_DIAG_NO_HW;
    snd.debug2 = 0;

    descr_api.type = DESCR_SOUND_DRIVER;
    descr_api.struct_ptr = (void *)&snd;
}

description_driver_api_t *driver_get_api(void)
{
    return &descr_api;
}
