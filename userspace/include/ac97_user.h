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

#ifndef AC97_USER_H
#define AC97_USER_H

//ac97_user.h — AC97-специфичные части Ring 3 ABI драйвера AC'97.
//
//Универсальный шаблон структур управления звуком (оп-коды 0x100..0x10F, shared-блок
//snd_uctl_t + кольцо семплов) вынесен в uaudio.h и одинаков для всех
//звуковых драйверов.
//Здесь — имя драйвера в реестре, приватный оп-код с деталями кодека и
//alias-имена для совместимости со старым только-AC97 API
//
//Схема работы Ring 3 с драйвером (см. uaudio.h / drv_format.h):
//  1. h = drv_open("ac97") — или drv_open("sound") через общую библиотеку;
//  2. drv_ioctl(h, DRV_IOCTL_GET_SHARED, &map) — отобразить shared-блок
//     (control-блок snd_uctl_t + кольцевой буфер семплов) в свою память;
//  3. Дальше программа пишет семплы в кольцо и двигает ctl->sw_pos сама, а драйвер по таймеру
//     (IRQ0) двигает ctl->hw_pos и подкармливает контроллер (LVI)
//  4. Управление (старт/стоп/параметры/громкость) — универсальные SND_UOP_*;
//     Детали контроллера — приватный AC97_OP_GET_INFO.

#include <stdint.h>
#include <stddef.h>
#include "syscall.h"
#include "../../drivers/include_drivers/drv_format.h"
#include "../../drivers/include_drivers/driver_sound_layer.h"
#include "uaudio.h"

//Имя драйвера в реестре менеджера (drv_user.c)
#define AC97_DRV_NAME "ac97"

//ctl-блок AC97 — универсальный snd_uctl_t;
//раскладка историческая, magic единый для всех звуковых драйверов.
typedef snd_uctl_t ac97_ctl_t;
#define AC97_CTL_MAGIC   SND_UCTL_MAGIC
#define AC97_CTL_ABI     SND_UCTL_ABI
#define AC97_ST_STOPPED  SND_UST_STOPPED
#define AC97_ST_RUNNING  SND_UST_RUNNING
typedef snd_uparams_t ac97_params_t;
typedef snd_uvolume_t ac97_volume_t;

//---------------- Приватные оп-коды (база 0x110) --------------------------
//0x100..0x10F заняты универсальными SND_UOP_* (см. uaudio.h), поэтому
//приватные AC97-операции начинаются с 0x110.
//Приватные SET_PARAMS / PREPARE / START / STOP / VOLUME / MUTE упразднены — их покрывают
//универсальные оп-коды, приватным остался только GET_INFO с карточкой, в которой есть то,
//чего нет в общем ABI (ID кодека, VRA, PCI BDF).
#define AC97_OP_GET_INFO     0x110  //arg = ac97_info_t* (out)

//---------------- карточка драйвера (AC97_OP_GET_INFO) --------------------
typedef struct ac97_info
{
    uint32_t abi;                 //AC97_CTL_ABI
    uint32_t enabled;             //контроллер найден
    uint32_t vendor_id1;          //ID1 кодека (0x8384 в QEMU)
    uint32_t vendor_id2;          //ID2 кодека (0x7600 в QEMU)
    uint32_t vra;                 //кодек поддерживает переменную частоту
    uint32_t rate;                //текущая частота
    uint32_t state;               //AC97_ST_* (== SND_UST_*)
    uint32_t underruns;
    uint32_t hw_pos;              //снимок позиции (монотонно)
    uint32_t pci_bdf;             //PCI_BDF(bus,dev,func) контроллера
} ac97_info_t;

//---------------- пользовательские обертки (userspace/lib/udrv.c) ---------
int drv_open(const char *name);
int drv_ioctl(int handle, uint32_t op, void *arg, uint32_t size);
int drv_close(int handle);

#endif /* AC97_USER_H */
