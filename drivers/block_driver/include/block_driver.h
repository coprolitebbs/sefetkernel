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

#ifndef BLOCK_DRIVER_H
#define BLOCK_DRIVER_H

#include <stdint.h>
#include "../../../include-kernel/bootinfo.h"
#include "../../../include-kernel/block.h"
#include "../../include_drivers/drv_format.h"

#define MAX_BLOCK_DEVICES  16
#define SECTOR_SIZE        512
#define PARENT_NONE        0xFFFFFFFFu

typedef struct
{
    char name[16];
    uint32_t sector_count;
    uint32_t flags;             //BLK_REMOVABLE | BLK_READONLY | BLK_PARTITION
    bool used;
    uint32_t parent_id;         //для раздела = id диска-родителя; для диска = PARENT_NONE
    uint64_t partition_offset;  //для раздела = LBA начала раздела; для диска = 0
    //Внешние функции, передаются из API других драйверов
    int (*read_fn)(void *priv, uint64_t lba, uint32_t count, void *buf);
    int (*write_fn)(void *priv, uint64_t lba, uint32_t count, const void *buf);
    void *priv;
} block_dev_entry_t;

//Частные данные раздела: Чтение/запись идут через диск-родитель со смещением
typedef struct
{
    uint32_t parent_id;   //id родительского диска
    uint64_t offset;      //LBA начала раздела на диске
    uint64_t sectors;     //размер раздела в секторах (контроль границ)
} part_priv_t;


typedef struct
{
    uint16_t base;
    uint8_t slave;
} ata_priv_t;


void driver_main(struct boot_info *boot);

description_driver_api_t *driver_get_api(void);

#endif
