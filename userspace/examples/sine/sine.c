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

//sine - демонстрация общей аудио-библиотеки (uaudio) без привязки к железу
//
//Попытки воспроизведения (первая удавшаяся выигрывает):
//  1. 44100 Гц, стерео, S16_LE - основной путь (AC97, SB16 16-bit DMA);
//  2. 44100 Гц, моно,  S16_LE - запасной;
//  3. 44100 Гц, стерео, S8     - 8-битный DMA;
//     мертвые комбинации драйвер сам отклоняет через SND_ERR_BADFORMAT после верификации
//     старта (по IRQ-статусу DSP и движению счетчика 8237), так что попытка либо играет,
//     либо быстро пропускается.
//Если драйвер отклоняет частоту (кодек без VRA — SigmaTel STAC9750/51 на CF-18
//фиксирован на 48 кГц), попытка откатывается на фактическую частоту драйвера
//(ctl->rate), и только потом уже генерируется и играется.
//
//Ожидание места в кольце и хвоста потока — с контролем застила:
//Если hw_pos не двигается ~1.5 с при непустом потоке, попытка считается неудавшейся
//(не заблокироваться навечно на сломанном пути).

#include "../../include/ustd.h"
#include "../../include/udrv.h"
#include "../../include/uaudio.h"

#define FREQ_HZ     440u
#define SECONDS     3u
#define AMPLITUDE   12000        //~ -14 dBFS
#define GEN_FRAMES  256          //генерируем кусками по 256 кадров
#define STALL_TICKS 150          //~1.5 с (тики 100 Гц) без прогресса = застил.

//step = FREQ * (2^32 / rate) — целочисленное приближение фазового шага
#define PHASE_STEP(rate) (FREQ_HZ * (0xFFFFFFFFu / (rate)))

static uint32_t frame_bytes(uint32_t channels, uint32_t format)
{
    return channels * (format == SND_FMT_S16_LE ? 2 : 1);
}

//Ожидание свободного места: 0 — есть bytes свободно, -1 — застил/смерть.
//Если поток уже стартовал — тогда стоп драйвера означает, что он похоронил путь после
//верификации (не ждать навечно: stall-счетчик сбрасывается пока state != RUNNING,
//без этой проверки ожидание зависает на мертвом пути навсегда)
static int wait_space(uint32_t bytes, uint32_t *last_hw, uint32_t *stall,
                      int started)
{
    uint32_t last_progress = get_ticks();   //Тик последнего прогресса
    for (;;)
    {
        snd_uctl_t *c = audio_ctl();
        uint32_t ahead = c->sw_pos - c->hw_pos;      //беззнаково, wrap-safe
        if (ahead > c->ring_bytes) ahead = c->ring_bytes;
        if (c->ring_bytes - ahead >= bytes) return 0;
        uint32_t now = get_ticks();
        if (c->state == SND_UST_RUNNING)
        {
            //Застил считаем только на бегущем потоке:
            //До START (прелоад) позиция железа законно стоит на нуле
            if (c->hw_pos != *last_hw)
            {
                *stall = 0;
                *last_hw = c->hw_pos;
                last_progress = now;
            }
            else if (now - last_progress >= STALL_TICKS)
            {
                return -1;
            }
        }
        else
        {
            *stall = 0;
            *last_hw = c->hw_pos;
            last_progress = now;
            if (started) return -1;      //поток остановлен драйвером
        }
        yield();
    }
}

//Ожидание доигрывания хвоста: 0 — всё сыграно, -1 — застил.
//Критерий — граница последнего ПОЛНОГО буфера (тот же, что в audio_drain):
//DMA у AC'97 двигается буферами (hw_pos = armed_bufs * buf_bytes, когда DMA
//доиграл до LVI), хвост потока короче буфера железо не возьмет никогда.
//Прежний критерий "hw_pos >= sw_pos" на невыровненном на буфер хвосте был
//недостижим, и попытка упиралась в 1.5 с таймаут с вердиктом "застряло",
//хотя звук уже был сыгран целиком (кейс CF-18 и QEMU; beep не спотыкался
//только потому, что заранее округлял длину потока до целых буферов)
static int wait_drain(uint32_t *last_hw, uint32_t *stall)
{
    snd_uctl_t *cc = audio_ctl();
    uint32_t target = (cc->sw_pos / cc->buf_bytes) * cc->buf_bytes;
    uint32_t last_progress = get_ticks();
    for (;;)
    {
        snd_uctl_t *c = audio_ctl();
        if (c->hw_pos >= target) return 0;
        uint32_t now = get_ticks();
        if (c->state != SND_UST_RUNNING) return -1;
        if (c->hw_pos != *last_hw)
        {
            *stall = 0;
            *last_hw = c->hw_pos;
            last_progress = now;
        }
        else if (now - last_progress >= STALL_TICKS)
        {
            return -1;
        }
        yield();
    }
}

//Генерация стерео-кадров S16 треугольной волны;
//Возврат — кол-во записанных байт
static uint32_t gen_s16(int16_t *out, uint32_t frames, uint32_t *phase,
                        uint32_t step)
{
    for (uint32_t i = 0; i < frames; i++)
    {
        uint32_t p16 = (*phase >> 16) & 0xFFFFu;
        int32_t v;
        if (p16 < 0x8000u) v = (int32_t)(p16 - 0x4000u);
        else               v = (int32_t)(0xC000u - p16);
        v = v * (int32_t)AMPLITUDE / 0x4000;
        *phase += step;
        int16_t s = (int16_t)v;
        out[i * 2 + 0] = s;
        out[i * 2 + 1] = s;
    }
    return frames * 2 * 2;
}

//Генерация моно-кадров S16 (запасной путь при мертвом стерео);
//Возврат - кот-во байтов
static uint32_t gen_s16_mono(int16_t *out, uint32_t frames, uint32_t *phase,
                             uint32_t step)
{
    for (uint32_t i = 0; i < frames; i++)
    {
        uint32_t p16 = (*phase >> 16) & 0xFFFFu;
        int32_t v;
        if (p16 < 0x8000u) v = (int32_t)(p16 - 0x4000u);
        else               v = (int32_t)(0xC000u - p16);
        v = v * (int32_t)AMPLITUDE / 0x4000;
        *phase += step;
        out[i] = (int16_t)v;
    }
    return frames * 2;
}

//Генерация стерео-кадров S8 (знаковый байт)
static uint32_t gen_s8(int8_t *out, uint32_t frames, uint32_t *phase,
                       uint32_t step)
{
    for (uint32_t i = 0; i < frames; i++)
    {
        uint32_t p16 = (*phase >> 16) & 0xFFFFu;
        int32_t v;
        if (p16 < 0x8000u) v = (int32_t)(p16 - 0x4000u);
        else               v = (int32_t)(0xC000u - p16);
        v = v * (int32_t)AMPLITUDE / 0x4000;
        *phase += step;
        int8_t s = (int8_t)(v / 128);
        out[i * 2 + 0] = s;
        out[i * 2 + 1] = s;
    }
    return frames * 2;
}

//Одна попытка:
//Конфигурация, прелоад, старт, дозапись, доигрывание хвоста.
//0 — сыграно полностью; -1 — застил/отказ (поток уже остановлен)
static int run_stream(uint32_t rate, uint32_t channels, uint32_t format)
{
    uint32_t fb = frame_bytes(channels, format);
    uint32_t step, total, preload, phase = 0;
    uint32_t done  = 0;
    uint32_t last_hw = 0, stall = 0;
    int started = 0;
    //Размер стека возьмем по самому большому чанку:
    //Стерео S16 = GEN_FRAMES * 4 байта (кадр = 2 канала x 2 байта)
    static uint8_t gen_buf[GEN_FRAMES * 4];

    if (audio_configure(rate, channels, format) != 0)
    {
        //Кодеки без VRA честно отклоняют чужую частоту (DRV_ERR_UNSUPPORTED):
        //SigmaTel STAC9750/51 на CF-18 фиксирован на 48 кГц, и попытка
        //configure(44100) там отказывает мгновенно, еще до DMA.
        //Откатываемся на фактическую частоту драйвера (ctl->rate) —
        //шаг фазы PHASE_STEP обязан считаться уже от фактической,
        //иначе тон уплывет (440 Гц превратится в ~478)
        uint32_t fixed = audio_ctl()->rate;
        if (!fixed || fixed == rate) return -1;
        if (audio_configure(fixed, channels, format) != 0) return -1;
        rate = fixed;
    }
    //После configure: частота известна точно, геометрия кольца (buf_bytes)
    //соответствует новому формату (моно-буферы вдвое короче стерео)
    step    = PHASE_STEP(rate);
    total   = rate * fb * SECONDS;
    preload = audio_ctl()->buf_bytes * 4;

    printf("sine: %d Гц, %d каналов, %s -> проигрывание\n",
           rate, channels, format == SND_FMT_S16_LE ? "S16_LE" : "S8");

    last_hw = audio_ctl()->hw_pos;
    while (done < total)
    {
        uint32_t frames = (total - done) / fb;
        if (frames > GEN_FRAMES) frames = GEN_FRAMES;
        uint32_t n;
        if (format == SND_FMT_S16_LE)
            n = (channels == 2)
                ? gen_s16((int16_t *)gen_buf, frames, &phase, step)
                : gen_s16_mono((int16_t *)gen_buf, frames, &phase, step);
        else
            n = gen_s8((int8_t *)gen_buf, frames, &phase, step);
        if (wait_space(n, &last_hw, &stall, started) != 0) return -1;
        audio_play(gen_buf, n);
        done += n;
        if (done >= preload && audio_ctl()->state == SND_UST_STOPPED)
        {
            if (audio_start() != 0) return -1;
            started = 1;
        }
    }

    if (wait_drain(&last_hw, &stall) != 0) return -1;
    audio_stop();
    return 0;
}

int main(int argc, char *argv[])
{
    (void)argc; (void)argv;

    printf("sine: Поиск аудио драйвера...\n");
    if (audio_init() != 0)
    {
        printf("sine: Аудио драйвер не обнаружен (drv_open(\"sound\") не удалось)\n");
        return 1;
    }

    snd_uctl_t *ctl = audio_ctl();
    printf("sine: ring=%d байт, buf=%d x%d\n",
           ctl->ring_bytes, ctl->buf_bytes, ctl->nbufs);

    audio_volume(SND_MIX_CH_MASTER, 80, 80);

    //Попытка 1: S16_LE стерео (основной путь)
    if (run_stream(44100, 2, SND_FMT_S16_LE) == 0)
    {
        printf("sine: Готово (S16_LE стерео). underruns=%d\n",
               audio_ctl()->underruns);
        audio_shutdown();
        return 0;
    }

    //Попытка 2: S16_LE моно (запасной путь; мертвую комбинацию драйвер отклонит после
    //верификации старта)
    printf("sine: S16 стерео застряло (stalled), пробуем моно...\n");
    audio_stop();
    if (run_stream(44100, 1, SND_FMT_S16_LE) == 0)
    {
        printf("sine: Готово (S16_LE моно). underruns=%d\n",
               audio_ctl()->underruns);
        audio_shutdown();
        return 0;
    }

    //Попытка 3: S8 стерео (8-битный DMA)
    printf("sine: S16 моно застряло (stalled), пробуем снова S8...\n");
    audio_stop();
    if (run_stream(44100, 2, SND_FMT_S8) == 0)
    {
        printf("sine: Готово (S8 fallback). underruns=%d\n",
               audio_ctl()->underruns);
        audio_shutdown();
        return 0;
    }

    printf("sine: Ошибка проигрывания\n");
    audio_shutdown();
    return 1;
}
