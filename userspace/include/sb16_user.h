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

#ifndef SB16_USER_H
#define SB16_USER_H

//sb16_user.h — приватный пользовательский ABI драйвера Sound Blaster 16.
//
//Подключается и драйвером (drivers/sb16_driver/sb16_driver.c), и Ring 3 утилитой sbconfig.
//Универсальные звуковые операции описаны в uaudio.h (SND_UOP_*, база 0x100) —
//они обязательны для любого DESCR_SOUND_DRIVER и здесь не повторяются.
//Приватные op-коды SB16 начинаются с 0x110, как договорились в uaudio.h (0x110+ —
//приватная зона драйвера).

#include <stdint.h>
#include "uaudio.h"    //snd_uctl_t, SND_UOP_*, SND_UST_* (единый звуковой ABI)
#include "../../drivers/include_drivers/drv_format.h"
#include "../../drivers/include_drivers/driver_sound_layer.h"

#define SB16_CTL_ABI        1

//---------------- приватные оп-коды (база 0x110) -------------------------

//Карточка драйвера: arg = sb16_info_t* (out)
#define SB16_OP_GET_INFO      0x110

//Перечитать /config/drivers/sb16.cfg и переинициализировать драйвер
//(детект DSP на новом io, перепривязка каналов DMA).
//Только при STOPPED; возвращает DRV_ERR_STATE, если поток играет.
//arg = NULL.
//Утилита sbconfig вызывает после правки конфига.
#define SB16_OP_APPLY_CONFIG  0x111

//---------------- карточка драйвера --------------------------------------
typedef struct sb16_info
{
    uint32_t abi;               //= SB16_CTL_ABI
    uint32_t enabled;           //DSP найден и драйвер готов
    uint8_t  dsp_major;         //версия DSP из 0xE1 (SB16 = 4.x)
    uint8_t  dsp_minor;
    uint8_t  pad[2];
    uint32_t io;                //база DSP (0x220 по умолчанию)
    uint32_t irq;               //IRQ из конфига (v1 не используется: опрос)
    uint32_t dma;               //8-битный канал ISA DMA (0..3), 0xFF = нет
    uint32_t hdma;              //16-битный канал ISA DMA (5..7), 0xFF = нет
    uint32_t rate;              //текущая частота потока
    uint32_t channels;          //текущие каналы
    uint32_t format;            //текущий формат (SND_FMT_*)
    uint32_t state;             //SND_UST_* из uaudio.h
    uint32_t hw_pos;            //проиграно байт (монотонно)
    uint32_t diag;              //SND_DIAG_* последней неудачи детекта
    uint32_t diag_val;          //значение-причина (io / версия DSP)
    uint32_t hdma_broken;       //1: 16-битный DMA не ожил после ретраев —
                                //S16_LE отклоняется, работает только U8
} sb16_info_t;

#endif /* SB16_USER_H */
