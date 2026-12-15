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

//beep.c — проверка звука:
//Используется только звуковая карта на базе AC'97 + воспроизведение через uaudio.

//Этап 1 (карточка):
//drv_open("ac97") + приватный AC97_OP_GET_INFO — тест AC97-интерфейса и карточка кодека (ID, VRA)
//На машине с ICH-контроллером (CF-18, QEMU с -device AC97) драйвер ответит enabled=1
//на машине без контроллера — enabled=0
//
//Этап 2 (воспроизведение):
//Общая библиотека uaudio подключается к активному звуковому драйверу
//(алиас "sound"; сама перебирает кандидатов и пропускает драйверы без железа) — на CF-18 это ac97,
//в QEMU с одним sb16 — sb16
//Сигнал: 440 Гц, треугольник, 5 секунд, стерео S16_LE, целочисленная арифметика
//(без FPU и 64-битного деления)

#include "../../include/ustd.h"
#include "../../include/udrv.h"
#include "../../include/ac97_user.h"

#define BEEP_FREQ_HZ     440u
#define BEEP_SECONDS     5u
#define BEEP_AMPLITUDE   12000        //~ -14 dBFS
//Шаг фазы: step = FREQ * 2^32 / RATE. Считается в 32 бита от фактической частоты драйвера
//(sb16 зажимает 48000 до 44100, ac97 оставляет 48000):
//step = FREQ * (0xFFFFFFFF / RATE) — одно 32-битное деление, без 64-битного деления и FPU

static uint32_t beep_frame(int16_t *out, uint32_t frames, uint32_t step,
                           uint32_t *phase)
{
    //Генерируем фреймы стерео-кадров треугольной волны
    //Возврат — число записанных байт (frames * каналы * 2)
    for (uint32_t i = 0; i < frames; i++)
    {
        uint32_t p16 = (*phase >> 16) & 0xFFFFu;
        int32_t v;
        if (p16 < 0x8000u) v = (int32_t)(p16 - 0x4000u);      //-0x4000..0x3FFF
        else               v = (int32_t)(0xC000u - p16);      //+0x3FFF..-0x4000
        v = v * (int32_t)BEEP_AMPLITUDE / 0x4000;
        *phase += step;
        int16_t s = (int16_t)v;
        out[i * 2 + 0] = s;
        out[i * 2 + 1] = s;
    }
    return frames * 2 * 2;
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    //Этап 1: карточка AC97 через приватный ioctl (тест AC97-интерфейса).
    //Драйвер открывается даже без железа — это нормально, спрашиваем карточку
    printf("БИП: инициализируем драйвер '%s'...\n", AC97_DRV_NAME);
    int h = drv_open(AC97_DRV_NAME);
    if (h >= 0)
    {
        ac97_info_t info;
        if (drv_ioctl(h, AC97_OP_GET_INFO, &info, sizeof(info)) == 0)
        {
            if (info.enabled)
                printf("БИП: кодек %x:%x vra=%d rate=%d (ac97)\n",
                       info.vendor_id1, info.vendor_id2, info.vra, info.rate);
            else
                printf("БИП: Не найден контроллер (Возможно, информация есть в бутлоге 'SND ac97.drv: ...')\n");
        }
        else
        {
            printf("БИП: ac97 GET_INFO дал ошибку\n");
        }
        drv_close(h);
    }
    else
    {
        printf("БИП: drv_open(ac97) дал ошибку: %d\n", h);
    }

    //Этап 2: воспроизведение через uaudio — подключаемся к активному
    //звуковому драйверу.
    //На машине без контроллера AC97 (в QEMU с одним sb16) это будет sb16
    //Библиотека перебирает кандидатов и пропускает драйверы без железа
    int rc = audio_init();
    if (rc != 0)
    {
        printf("БИП: Не найден подходящий звуковой драйвер (rc=%d)\n", rc);
        return 1;
    }

    snd_uctl_t *ctl = audio_ctl();
    audio_volume(SND_MIX_CH_MASTER, 90, 90);
    if (audio_configure(48000, 2, SND_FMT_S16_LE) != 0)
    {
        printf("БИП: audio_configure прошло с ошибкой\n");
        audio_shutdown();
        return 1;
    }

    uint32_t rate = ctl->rate;                //фактическая (sb16 может зажать)
    uint32_t bufb = ctl->buf_bytes;
    uint32_t step = BEEP_FREQ_HZ * (0xFFFFFFFFu / rate);   //см. коммент выше
    //Длина потока: 5 c, округленная вниз до целых аппаратных буферов —
    //DMA двигается буферами, хвост короче буфера не сыграет
    uint32_t total = (rate * 2 * 2 * BEEP_SECONDS / bufb) * bufb;

    printf("БИП: играем сэмпл %d Гц треугольник, %d сек (ring=%d buf=%d)\n",
           BEEP_FREQ_HZ, BEEP_SECONDS, ctl->ring_bytes, bufb);

    //Генерация в bounce-буфер; audio_play сам ждет места в кольце (audio_wait внутри)
    //и коммитит по кольцу с любыми границами
    static uint8_t chunk[4096];
    uint32_t phase = 0;
    uint32_t done = 0;
    //Старт после двух залитых буферов.
    //Больше нельзя: usable у audio_play = ring_bytes - 2*buf_bytes,
    //и прелоад крупнее (как 4 буфера у sb16 с кольцом ровно в 4 буфера) упирался бы в этот лимит,
    //audio_play легально отказывал бы на остановленном потоке (space не растет, пока DMA стоит)
    uint32_t preload = 2 * bufb;
    if (preload > ctl->ring_bytes / 2)
        preload = ctl->ring_bytes / 2;
    uint32_t next_report = rate * 2 * 2;      //отчет раз в секунду
    int started = 0;
    while (done < total)
    {
        uint32_t n = total - done;
        if (n > sizeof(chunk)) n = sizeof(chunk);
        n &= ~3u;                             //кратно стерео-кадру (4 Б)
        beep_frame((int16_t *)chunk, n / 4, step, &phase);
        if (audio_play(chunk, n) != 0)
        {
            printf("БИП: audio_play сломался на %d\n", done);
            audio_stop();
            audio_shutdown();
            return 1;
        }
        done += n;

        //Стартуем, когда в кольце уже есть запас
        if (!started && done >= preload && ctl->state == SND_UST_STOPPED)
        {
            if (audio_start() != 0)
            {
                printf("БИП: audio_start завершен с ошибкой\n");
                audio_shutdown();
                return 1;
            }
            started = 1;
        }

        if (ctl->hw_pos >= next_report)
        {
            //%% не поддерживается userspace-printf'ом — пишем "pct"
            printf("БИП: Проиграно %d процентов (underruns=%d)\n",
                   (int)(ctl->hw_pos * 100 / total), ctl->underruns);
            next_report += rate * 2 * 2;
        }
    }

    if (audio_drain() != 0)
        printf("БИП: Поток прервался (underruns=%d)\n", ctl->underruns);
    audio_stop();
    printf("БИП: Готово. underruns=%d overruns=%d\n", ctl->underruns, ctl->overruns);

    audio_shutdown();
    return 0;
}
