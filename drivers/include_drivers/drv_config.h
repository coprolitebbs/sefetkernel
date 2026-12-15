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

#ifndef DRV_CONFIG_H
#define DRV_CONFIG_H

//drv_config.h — универсальный механизм конфигурирования драйверов.
//
//Суть
//  У каждого .drv-модуля может быть текстовый конфиг
//      /config/drivers/<имя>.cfg
//  например /config/drivers/sb16.cfg
//  в формате ядерного парсера config.c:
//  секции {main}, ключ=значение, комментарии // и переносимые значения (int/hex/bool/float/string).
//  boot.cfg при этом остается чистым списком, что грузить ([driver_N] name=...),
//  а все параметры конкретного драйвера живут в его собственном файле
//
//Как драйвер получает доступ
//  VFS и парсер живут в ядре, драйверу (Ring 0 ELF-модулю) они доступны только через пришитые указатели.
//  Слой (sound_layer.c и в будущем остальные) пришивает драйверу drv_cfg_api_t —
//  тонкие обертки над config.c.
//  Драйвер сам открывает свой файл и читает ключи с дефолтами:
//  конфига может не быть (свежий образ) — это нормальная ситуация, все
//  cfg_read_* возвращают default_val.
//
//Когда читать
//  Указатель появляется только после пришивки рантайма, поэтому читать конфиг в driver_main нельзя.
//  Правильное место — late_init() (snd_driver_t->late_init):
//  sound_layer вызывает его при регистрации, когда malloc/yield/DMA/cfg_api уже пришиты,
//  а в реестр драйвер еще не попал.
//  Живое применение после правки конфига — приватный оп-код драйвера (у SB16 — SB16_OP_APPLY_CONFIG, см. sb16_user.h).
//
//Кто пишет конфиг
//  Ring 3: утилита (sbconfig для SB16) собирает текст файла и пишет его через VFS
//  (open/u_write/close, FS_OPEN_WRITE|TRUNCATE|CREATE), затем просит драйвер применить
//  параметры ioctl'ом. Перезагрузка не нужна

#include <stdint.h>
#include <stdbool.h>
#include "../../include-kernel/config.h"

#define DRV_CFG_ABI_VERSION 1

typedef struct drv_cfg_api
{
    uint32_t version;                       //= DRV_CFG_ABI_VERSION
    void *priv;                             //основная служебная стуктура

    //Тонкие обертки над config.c/VFS:
    //Семантика в точности как у cfg_* из include-kernel/config.h.
    //Отсутствующий файл или ключ даст default_val.
    cfg_file_t *(*open)(const char *path, uint32_t flags, bool use_bufferisation);
    void        (*close)(cfg_file_t *cfg_file);
    int         (*read_string)(cfg_file_t *cfg, const char *section, const char *key,
                               const char *default_val, char *out_value, int max_len);
    int         (*read_int)(cfg_file_t *cfg, const char *section, const char *key, int default_val);
    bool        (*read_bool)(cfg_file_t *cfg, const char *section, const char *key, bool default_val);
    uint32_t    (*read_hex)(cfg_file_t *cfg, const char *section, const char *key, uint32_t default_val);
} drv_cfg_api_t;

#endif /* DRV_CONFIG_H */
