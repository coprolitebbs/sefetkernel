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


#ifndef SOUND_LAYER_H
#define SOUND_LAYER_H

#include "../drivers/include_drivers/driver_sound_layer.h"

//================= API реестра звука (реализовано в sound_layer.c) ==============
//Вызывается только из кода ядра. Драйверы получают слой неявно:
//их snd_driver_t регистрируется ядром после загрузки ELF-модуля.
//
//Ring 3 с ядром напрямую не работает:
//Пользователи подключаются через drv_open("sound") и универсальные SND_UOP_*
//(см. userspace/include/uaudio.h) - это интерфейс менеджера drv_user.c, а не слоя.

void init_sound_layer(void);

//реестр драйверов
int sound_layer_register_driver(snd_driver_t *drv);     //Автопереключение по priority,
                                                        //публикация алиаса "sound"
int sound_layer_unregister_driver(const char *name);
int sound_layer_activate_driver(const char *name);
snd_driver_t *sound_layer_get_active(void);
uint32_t sound_layer_get_driver_count(void);

#endif
