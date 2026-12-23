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

#include "include/ext2_disk.h"
#include "include/ext2_internal.h"
#include "../../include-kernel/bootinfo.h"
#include "../../include-kernel/lib.h"
#include "../../include-kernel/ports_io.h"
#include "include/ext2_driver.h"

//Освобождает один физический блок в битовой карте его группы
//Возвращает 1 если блок был занят и освобождён, 0 если он уже был свободен,
//отрицательный FS_* при ошибке.
int ext2_free_single_block(ext2_volume_t *vol, uint32_t block_no)
{
    if (block_no == 0) return 0;

    //Отсекаем метаданные группы 0 (блок 1 = SB, 2 = BGDT при block_size 1024)
    //if (block_no == 1 || block_no == 2) return FS_CORRUPTED;
    //if (block_no < vol->sb.s_first_data_block) return FS_CORRUPTED;
    if (vol->sb.s_first_data_block == 1 && (block_no == 1 || block_no == 2)) return FS_CORRUPTED;

    uint32_t rel = block_no - vol->sb.s_first_data_block;
    uint32_t group = rel / vol->sb.s_blocks_per_group;
    uint32_t idx_in_group = rel % vol->sb.s_blocks_per_group;

    if (group >= vol->groups_count) return FS_CORRUPTED;

    uint8_t *bg_desc_bytes = vol->bg_desc_table + (group * 32);
    uint32_t block_bitmap_no = *(uint32_t *)(bg_desc_bytes + 0);
    if (block_bitmap_no == 0) return FS_CORRUPTED;

    uint8_t *bitmap_buf = (uint8_t *)api_ptr->malloc_ptr(vol->block_size);
    if (!bitmap_buf) return FS_IO_ERROR;

    int r = ext2_read_block(vol, block_bitmap_no, bitmap_buf);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(bitmap_buf);
        return r;
    }

    uint32_t byte_idx = idx_in_group / 8;
    uint32_t bit_idx  = idx_in_group % 8;

    //Если бит не выставлен — блок уже свободен, тихо выходим
    if (!(bitmap_buf[byte_idx] & (1 << bit_idx)))
    {
        api_ptr->free_ptr(bitmap_buf);
        return 0;
    }

    bitmap_buf[byte_idx] &= ~(1 << bit_idx);

    r = ext2_write_block(vol, block_bitmap_no, bitmap_buf);
    api_ptr->free_ptr(bitmap_buf);
    if (r != FS_OK) return r;

    uint16_t *free_blocks_ptr = (uint16_t *)(bg_desc_bytes + 12);
    if (*free_blocks_ptr < 0xFFFF) (*free_blocks_ptr)++;
    if (vol->sb.s_free_blocks_count < 0xFFFFFFFF) vol->sb.s_free_blocks_count++;

    return 1;
}



//Рекурсивно освобождает дерево блоков, начиная с block_no
//depth: 0 = сам блок является data-блоком,
//       1 = single indirect (в нём лежат указатели на data),
//       2 = double indirect, 3 = triple indirect.
//Возвращает число освобождённых блоков (data + metadata) или FS_* при ошибке.
int ext2_free_block_tree(ext2_volume_t *vol, uint32_t block_no, int depth)
{
    if (block_no == 0) return 0;

    int total_freed = 0;
    uint32_t ptrs = vol->block_size / 4;

    if (depth > 0)
    {
        uint32_t *indirect_buf = (uint32_t *)api_ptr->malloc_ptr(vol->block_size);
        if (!indirect_buf) return FS_IO_ERROR;

        int r = ext2_read_block(vol, block_no, (uint8_t *)indirect_buf);
        if (r != FS_OK)
        {
            api_ptr->free_ptr(indirect_buf);
            return r;
        }

        for (uint32_t i = 0; i < ptrs; i++)
        {
            if (indirect_buf[i] == 0) continue;
            int sub = ext2_free_block_tree(vol, indirect_buf[i], depth - 1);
            if (sub < 0)
            {
                api_ptr->free_ptr(indirect_buf);
                return sub;
            }
            total_freed += sub;
        }
        api_ptr->free_ptr(indirect_buf);
    }

    // Освобождаем сам блок (это либо data-блок при depth==0, либо таблица)
    int fr = ext2_free_single_block(vol, block_no);
    if (fr < 0) return fr;
    return total_freed + fr;
}

//Полностью освобождает все данные инода и зануляет i_size / i_blocks / i_block[]
//Инод in-memory обновляется, затем записывается на диск
//Метаданные группы (BGDT) и суперблок синхронизируются
int ext2_truncate_inode(ext2_volume_t *vol, uint32_t inode_no, ext2_inode_t *inode)
{
    if (!vol || !inode || !vol->mounted) return FS_IO_ERROR;
    //Не позволяем случайно обнулить каталог
    if ((inode->i_mode & 0xF000) == 0x4000) return FS_ACCESS_DENIED;
    //Прямые блоки 0..11
    for (int i = 0; i < 12; i++)
    {
        if (inode->i_block[i] == 0) continue;
        int r = ext2_free_single_block(vol, inode->i_block[i]);
        if (r < 0) return r;
        inode->i_block[i] = 0;
    }

    //Одинарная косвенность (i_block[12])
    if (inode->i_block[12] != 0)
    {
        int r = ext2_free_block_tree(vol, inode->i_block[12], 1);
        if (r < 0) return r;
        inode->i_block[12] = 0;
    }

    //Двойная косвенность (i_block[13])
    if (inode->i_block[13] != 0)
    {
        int r = ext2_free_block_tree(vol, inode->i_block[13], 2);
        if (r < 0) return r;
        inode->i_block[13] = 0;
    }

    //Тройная косвенность (i_block[14])
    if (inode->i_block[14] != 0)
    {
        int r = ext2_free_block_tree(vol, inode->i_block[14], 3);
        if (r < 0) return r;
        inode->i_block[14] = 0;
    }

    //Обнуляем размеры
    inode->i_size   = 0;
    inode->i_blocks = 0;

    //Пишем инод обратно на диск
    int wr = ext2_write_inode(vol, inode_no, inode);
    if (wr != FS_OK) return wr;

    //Синхронизируем BGDT и суперблок (в них инкрементированы счётчики свободного)
    uint32_t bgdt_block = (vol->block_size == 1024) ? 2 : 1;
    uint32_t bgdt_lba = vol->partition_start_lba + (bgdt_block * vol->sectors_per_block);
    uint32_t bgdt_size_bytes = vol->groups_count * sizeof(ext2_bg_desc_t);
    uint32_t bgdt_sectors = (bgdt_size_bytes + 512 - 1) / 512;
    ext2_disk_write_sectors_via(vol, bgdt_lba, bgdt_sectors, vol->bg_desc_table);

    uint32_t sb_lba = vol->partition_start_lba + 2;
    uint8_t *sb_save_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
    if (sb_save_buf)
    {
        if (ext2_disk_read_sectors_via(vol, sb_lba, 2, sb_save_buf) == FS_OK)
        {
            memcpy(sb_save_buf, &vol->sb, sizeof(ext2_superblock_t));
            ext2_disk_write_sectors_via(vol, sb_lba, 2, sb_save_buf);
        }
        api_ptr->free_ptr(sb_save_buf);
    }

    return FS_OK;
}





int ext2_disk_read_sectors(uint32_t lba, uint32_t count, void *buf)
{
    uint16_t *ptr = (uint16_t *)buf;

    //if (vol && vol->schedule_lock_ptr) *vol->schedule_lock_ptr = 1;

    for (int i = 0; i < count; i++)
    {
        //Выбор диска (Master) и старших 4 бит LBA
        outb(0x1F6, 0xE0 | (((lba + i) >> 24) & 0x0F));

        //Задержка 400нс для старых контроллеров и жесткого KVM-тайминга
        inb(0x1F7);
        inb(0x1F7);
        inb(0x1F7);
        inb(0x1F7);

        outb(0x1F2, 1); //Читаем строго по 1 сектору для стабильности PIO
        outb(0x1F3, (uint8_t)(lba + i));
        outb(0x1F4, (uint8_t)((lba + i) >> 8));
        outb(0x1F5, (uint8_t)((lba + i) >> 16));
        outb(0x1F7, 0x20); //Команда - чтение секторов с повтором

        //Ожидание готовности данных (BSY=0, DRQ=1)
        uint32_t timeout = 500000;
        uint8_t status;
        while (timeout--)
        {
            status = inb(0x1F7);
            if (!(status & 0x80) && (status & 0x08)) break;
        }

        // Проверяем на таймаут или бит ошибки ERR (бит 0)
        if (timeout == 0 || (status & 0x01))
        {
            if (inb(0x1F7) & 0x08)                   //DRQ залип
            {
                __asm__ __volatile__("cld");
                for (int i = 0; i < 256; i++) inw(0x1F0);
            }
            return FS_IO_ERROR;
        }

        //Обязательный сброс флага направления перед чтением строк портов
        __asm__ __volatile__("cld");

        //Читаем 256 слов (512 байт) в буфер
        insw(0x1F0, ptr + (i * 256), 256);
    }

    //if (vol && vol->schedule_lock_ptr) *vol->schedule_lock_ptr = 0;

    return FS_OK;
}





int ext2_disk_read_sectors_via(ext2_volume_t *vol, uint32_t lba, uint32_t count, void *buf)
{
    if (!vol) return FS_IO_ERROR;
    int r;
    uint8_t ksl_we0 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);
    if (api_ptr->block_device_driver_enabled && api_ptr->block)
    {
        //uint32_t ppp = vol->drive;
        r = api_ptr->block->read(vol->drive, (uint64_t)lba, count, buf);
    }
    else
    {
        r = ext2_disk_read_sectors(lba, count, buf);
    }
    KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we0);
    return r;
}




int ext2_read_block(ext2_volume_t *vol, uint32_t block, void *buf)
{
    if (!vol || !vol->mounted || block == 0) return FS_IO_ERROR;

    uint32_t lba = vol->partition_start_lba + (block * vol->sectors_per_block);

    int res;
    uint8_t ksl_we1 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);

    if (api_ptr->block_device_driver_enabled && api_ptr->block)
    {
        //uint32_t ppp = vol->drive;
        res = api_ptr->block->read(vol->drive, (uint64_t)lba, vol->sectors_per_block, buf);
    }
    else
    {
        res = ext2_disk_read_sectors(lba, vol->sectors_per_block, buf);
    }

    KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we1);
    return res;
}





int ext2_read_inode(ext2_volume_t *vol, uint32_t inode_no, ext2_inode_t *out_inode)
{
    //vol->drive = 0;
    if (!vol || inode_no == 0 || !out_inode) return FS_IO_ERROR;

    uint32_t inodes_per_group = vol->sb.s_inodes_per_group;
    uint32_t group = (inode_no - 1) / inodes_per_group;
    uint32_t index = (inode_no - 1) % inodes_per_group;

    if (group >= vol->groups_count) return FS_IO_ERROR;

    ext2_bg_desc_t *bg_desc = (ext2_bg_desc_t *)(vol->bg_desc_table + (group * 32));
    uint32_t inode_table_start_block = bg_desc->bg_inode_table;

    if (inode_table_start_block == 0) return FS_CORRUPTED;

    uint32_t inode_table_start_lba = vol->partition_start_lba + (inode_table_start_block * vol->sectors_per_block);

    uint32_t sector_offset = index >> 2; //index / 4
    uint32_t offset_in_sector = (index & 3) << 7;  //(index % 4) * 128

    uint32_t target_lba = (uint32_t)inode_table_start_lba + (uint32_t)sector_offset;

    //uint8_t *sector_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
    //uint8_t sector_buf[4096];
    uint8_t sector_buf[512] __attribute__((aligned(4)));
    if (!sector_buf) return FS_IO_ERROR;

    int r = FS_IO_ERROR;
    uint8_t ksl_we2 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);
    //vol->drive = 0;
    if (api_ptr->block_device_driver_enabled && api_ptr->block)
    {
        //блок-драйвер знает про транспорт
        r = api_ptr->block->read(vol->drive, (uint64_t)target_lba, 1, sector_buf);
    }
    else
    {
        r = ext2_disk_read_sectors(target_lba, 1, sector_buf);
    }
    KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we2);

    if (r != FS_OK)
    {
        //api_ptr->free_ptr(sector_buf);
        return r;
    }

    memcpy(out_inode, sector_buf + offset_in_sector, sizeof(ext2_inode_t));

    //api_ptr->free_ptr(sector_buf);
    return FS_OK;
}




int ext2_disk_write_sectors(uint32_t lba, uint32_t count, const void *buf)
{
    const uint16_t *ptr = (const uint16_t *)buf;

    for (int i = 0; i < count; i++)
    {
        //Выбор диска и передача LBA
        outb(0x1F6, 0xE0 | (((lba + i) >> 24) & 0x0F));

        //Дадим время контроллеру обработать выбор диска (400нс)
        inb(0x1F7);
        inb(0x1F7);
        inb(0x1F7);
        inb(0x1F7);

        //Ждём, пока диск освободится от прошлых операций (очистится BSY)
        uint32_t pre_timeout = 100000;
        while ((inb(0x1F7) & 0x80) && --pre_timeout);

        outb(0x1F2, 1);
        outb(0x1F3, (uint8_t)(lba + i));
        outb(0x1F4, (uint8_t)((lba + i) >> 8));
        outb(0x1F5, (uint8_t)((lba + i) >> 16));
        outb(0x1F7, 0x30); //Команда: Запись секторов

        //Ждем готовности внутреннего буфера диска к приёму данных (DRQ=1)
        uint32_t timeout = 500000;
        uint8_t status;
        while (timeout--)
        {
            status = inb(0x1F7);
            if (!(status & 0x80) && (status & 0x08)) break;
        }

        if (timeout == 0 || (status & 0x01)) return FS_IO_ERROR;

        __asm__ __volatile__("cld");
        outsw(0x1F0, ptr + (i * 256), 256);

        //Ждём, пока диск физически сбросит сектор на блины
        timeout = 500000;
        while (timeout--)
        {
            status = inb(0x1F7);
            if (!(status & 0x80)) break;
        }

        if (timeout == 0 || (status & 0x01)) return FS_IO_ERROR;
    }

    return FS_OK;
}

int ext2_disk_write_sectors_via(ext2_volume_t *vol, uint32_t lba, uint32_t count, const void *buf)
{
    if (!vol) return FS_IO_ERROR;
    int r;
    uint8_t ksl_we3 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);
    if (api_ptr && api_ptr->block_device_driver_enabled && api_ptr->block)
    {
        r = api_ptr->block->write(vol->drive, (uint64_t)lba, count, buf);
    }
    else
    {
        r = ext2_disk_write_sectors(lba, count, buf);
    }
    KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we3);
    return r;
}


int ext2_write_block(ext2_volume_t *vol, uint32_t block, const void *buf)
{
    if (!vol || !vol->mounted || block == 0 || !buf) return FS_IO_ERROR;
    if (vol->sb.s_first_data_block == 1 && (block == 1 || block == 2)) return FS_CORRUPTED;

    uint32_t lba = vol->partition_start_lba + (block * vol->sectors_per_block);

    int res;
    uint8_t ksl_we4 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);

    if (api_ptr->block_device_driver_enabled && api_ptr->block)
    {
        res = api_ptr->block->write(vol->drive, (uint64_t)lba, vol->sectors_per_block, buf);
    }
    else
    {
        res = ext2_disk_write_sectors(lba, vol->sectors_per_block, buf);
    }

    KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we4);
    return res;
}


int ext2_write_inode(ext2_volume_t *vol, uint32_t inode_no, const ext2_inode_t *in_inode)
{
    if (!vol || inode_no == 0 || !in_inode) return FS_IO_ERROR;

    uint32_t inodes_per_group = vol->sb.s_inodes_per_group;
    uint32_t group = (inode_no - 1) / inodes_per_group;
    uint32_t index = (inode_no - 1) % inodes_per_group;

    if (group >= vol->groups_count) return FS_IO_ERROR;

    ext2_bg_desc_t *bg_desc = (ext2_bg_desc_t *)(vol->bg_desc_table + (group * 32));
    uint32_t inode_table_start_block = bg_desc->bg_inode_table;

    if (inode_table_start_block == 0) return FS_CORRUPTED;

    uint32_t inode_table_start_lba = vol->partition_start_lba + (inode_table_start_block * vol->sectors_per_block);

    uint32_t sector_offset = index >> 2;
    uint32_t offset_in_sector = (index & 3) << 7;

    uint32_t target_lba = inode_table_start_lba + sector_offset;

    uint8_t sector_buf[512] __attribute__((aligned(4)));

    int r = FS_IO_ERROR;
    uint8_t ksl_we5 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);
    if (api_ptr->block_device_driver_enabled && api_ptr->block)
    {
        //блок-драйвер знает про транспорт
        r = api_ptr->block->read(vol->drive, (uint64_t)target_lba, 1, sector_buf);
    }
    else
    {
        r = ext2_disk_read_sectors(target_lba, 1, sector_buf);
    }
    KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we5);
    if (r != FS_OK) return r;

    memcpy(sector_buf + offset_in_sector, in_inode, sizeof(ext2_inode_t));

    uint8_t ksl_we6 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);
    if (api_ptr->block_device_driver_enabled && api_ptr->block)
    {
        r = api_ptr->block->write(vol->drive, (uint64_t)target_lba, 1, sector_buf);
    }
    else
    {
        r = ext2_disk_write_sectors(target_lba, 1, sector_buf);
    }
    KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we6);
    return r;
}



//ext2_alloc_block: Поиск свободного блока.
int ext2_alloc_block(ext2_volume_t *vol, uint32_t group, uint32_t *out_block_no)
{
    if (!vol || !out_block_no || group >= vol->groups_count) return FS_IO_ERROR;

    uint32_t bpg_bits = vol->sb.s_blocks_per_group;

    //Перебор групп: начиная с запрошенной, при заполнении - следующая по кругу
    for (uint32_t try_g = 0; try_g < vol->groups_count; try_g++)
    {
        uint32_t g = (group + try_g) % vol->groups_count;
        uint8_t *bg_desc_bytes = vol->bg_desc_table + (g * 32);
        uint32_t block_bitmap_no = *(uint32_t *)(bg_desc_bytes + 0);

        if (block_bitmap_no == 0) continue;

        uint8_t *bitmap_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
        if (!bitmap_buf) return FS_IO_ERROR;

        uint32_t found_bit = 0xFFFFFFFF;
        bool garbage = false;

        //До 3 попыток чтения:
        //Контроллер диска может вернуть нули (буфер не успел заполниться)
        //или 0xFF (прочитали порт данных без DRQ) - оба варианта
        //выглядят как "карта полна"/"карта пуста"
        for (int retry = 0; retry < 3; retry++)
        {
            int r = ext2_read_block(vol, block_bitmap_no, bitmap_buf);
            if (r != FS_OK)
            {
                garbage = true;
                continue;
            }

            //В группе 0 системные метаданные заняты:
            //биты 0 и 1 (блоки 1 = SB, 2 = BGDT при block_size 1024) всегда 1.
            //Чистый ноль в первых двух байтах - мусор, а не карта
            if (g == 0 && bitmap_buf[0] == 0x00 && bitmap_buf[1] == 0x00)
            {
                garbage = true;
                //Небольшая пауза перед перечитыванием
                uint32_t delay = 10000;
                while (delay--)
                {
                    inb(0x1F7);
                }
                continue;
            }

            //Ищем первый свободный (нулевой) бит внутри группы:
            //биты за bpg - мусор хвоста блока карты, их не трогаем
            found_bit = 0xFFFFFFFF;
            for (uint32_t i = 0; i < vol->block_size && (i * 8) < bpg_bits; i++)
            {
                if (bitmap_buf[i] != 0xFF)
                {
                    for (int bit = 0; bit < 8; bit++)
                    {
                        uint32_t potential_bit = (i * 8) + bit;
                        if (potential_bit >= bpg_bits) break;
                        if (!(bitmap_buf[i] & (1 << bit)))
                        {
                            bitmap_buf[i] |= (1 << bit);
                            found_bit = potential_bit;
                            break;
                        }
                    }
                }
                if (found_bit != 0xFFFFFFFF) break;
            }

            if (found_bit != 0xFFFFFFFF)
            {
                garbage = false;
                break;   //нашли - выходим из ретраев
            }

            //Свободных битов нет. Сверяемся с дескриптором группы:
            //Обещаны свободные блоки, а карта полна - карта битая (мусор PIO)
            uint16_t free_in_desc = *(uint16_t *)(bg_desc_bytes + 12);
            if (free_in_desc > 0)
            {
                garbage = true;
                continue;
            }

            garbage = false;   //карта честно полна - места в группе нет
            break;
        }

        if (found_bit != 0xFFFFFFFF)
        {
            //Абсолютный номер блока
            uint32_t absolute_block_no = found_bit + vol->sb.s_first_data_block + (g * vol->sb.s_blocks_per_group);

            //Запишем измененную битовую карту блоков обратно на диск
            int r = ext2_write_block(vol, block_bitmap_no, bitmap_buf);

            api_ptr->free_ptr(bitmap_buf);
            if (r != FS_OK) return r;

            // Модифицируем счетчики свободных блоков в дескрипторе группы
            uint16_t *free_blocks_ptr = (uint16_t *)(bg_desc_bytes + 12);
            if (*free_blocks_ptr > 0)
            {
                (*free_blocks_ptr)--;
            }

            //Сохраняем всю измененную таблицу дескрипторов групп обратно на диск
            uint32_t bgdt_block = (vol->block_size == 1024) ? 2 : 1;
            uint32_t bgdt_lba = vol->partition_start_lba + (bgdt_block * vol->sectors_per_block);
            uint32_t bgdt_size_bytes = vol->groups_count * sizeof(ext2_bg_desc_t);
            uint32_t bgdt_sectors = (bgdt_size_bytes + 512 - 1) / 512;

            //r = ext2_disk_write_sectors(bgdt_lba, bgdt_sectors, vol->bg_desc_table);
            r = ext2_disk_write_sectors_via(vol, bgdt_lba, bgdt_sectors, vol->bg_desc_table);
            if (r != FS_OK) return r;

            //Модифицируем общий счетчик свободных блоков в суперблоке (RAM)
            if (vol->sb.s_free_blocks_count > 0)
            {
                vol->sb.s_free_blocks_count--;
            }

            //Сбрасываем обновленный суперблок обратно на диск (LBA раздела + 2 сектора)
            uint32_t sb_lba = vol->partition_start_lba + 2;
            uint8_t *sb_save_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
            if (!sb_save_buf) return FS_IO_ERROR;

            r = ext2_disk_read_sectors_via(vol, sb_lba, 2, sb_save_buf);
            if (r != FS_OK)
            {
                api_ptr->free_ptr(sb_save_buf);
                return r;
            }

            memcpy(sb_save_buf, &vol->sb, sizeof(ext2_superblock_t));

            r = ext2_disk_write_sectors_via(vol, sb_lba, 2, sb_save_buf);
            api_ptr->free_ptr(sb_save_buf);
            if (r != FS_OK) return r;

            *out_block_no = absolute_block_no;
            return FS_OK;
        }

        api_ptr->free_ptr(bitmap_buf);

        //После всех ретраев карта все равно битая - не притворяемся, что "нет места"
        if (garbage) return FS_IO_ERROR;

        //Группа честно полна - пробуем следующую
    }

    return FS_NO_SPACE;
}



//ext2_alloc_inode: Поиск свободного инода.
int ext2_alloc_inode(ext2_volume_t *vol, uint32_t group, uint32_t *out_inode_no)
{
    if (!vol || !out_inode_no || group >= vol->groups_count) return FS_IO_ERROR;

    uint32_t inodes_per_group = vol->sb.s_inodes_per_group;
    uint32_t bytes_to_check = (inodes_per_group + 7) / 8;

    //Перебор групп: начиная с запрошенной, при заполнении - следующая по кругу
    for (uint32_t try_g = 0; try_g < vol->groups_count; try_g++)
    {
        uint32_t g = (group + try_g) % vol->groups_count;
        //Адрес дескриптора нужной группы в кэше ядра
        uint8_t *bg_desc_bytes = vol->bg_desc_table + (g * 32);
        //Адрес карты инодов группы (смещение 4 байта)
        uint32_t inode_bitmap_no = *(uint32_t *)(bg_desc_bytes + 4);
        if (inode_bitmap_no == 0) continue;

        uint8_t *bitmap_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
        if (!bitmap_buf) return FS_IO_ERROR;

        uint32_t found_bit = 0xFFFFFFFF;
        bool garbage = false;

        //До 3 попыток чтения: Мусорный сектор выглядит как "все иноды заняты"
        for (int retry = 0; retry < 3; retry++)
        {
            int r = ext2_read_block(vol, inode_bitmap_no, bitmap_buf);
            if (r != FS_OK)
            {
                garbage = true;
                continue;
            }

            //Санити-чек группы 0: Иноды 1..8 зарезервированы (1..10 - метаданные),
            //нулевой байт ее карты всегда 0xFF. Иной мусор - перечитываем.
            //А полностью нулевая карта - тоже мусор (буфер не заполнился)
            if (g == 0 && (bitmap_buf[0] != 0xFF || bitmap_buf[1] == 0x00))
            {
                garbage = true;
                //Небольшая пауза перед перечитыванием
                uint32_t delay = 10000;
                while (delay--)
                {
                    inb(0x1F7);
                }
                continue;
            }

            //Ищем первый свободный (нулевой) бит
            found_bit = 0xFFFFFFFF;
            for (uint32_t i = 0; i < bytes_to_check; i++)
            {
                if (bitmap_buf[i] != 0xFF)
                {
                    for (int bit = 0; bit < 8; bit++)
                    {
                        if (!(bitmap_buf[i] & (1 << bit)))
                        {
                            uint32_t potential_bit = (i * 8) + bit;
                            if (potential_bit < inodes_per_group)
                            {
                                bitmap_buf[i] |= (1 << bit);
                                found_bit = potential_bit;
                                break;
                            }
                        }
                    }
                }
                if (found_bit != 0xFFFFFFFF) break;
            }

            if (found_bit != 0xFFFFFFFF)
            {
                garbage = false;
                break;   //нашли - выходим из ретраев
            }

            //Свободных инодов нет. Сверяемся с дескриптором группы
            uint16_t free_in_desc = *(uint16_t *)(bg_desc_bytes + 14);
            if (free_in_desc > 0)
            {
                garbage = true;
                continue;
            }

            garbage = false;   //карта честно полна - места в группе нет
            break;
        }

        if (found_bit != 0xFFFFFFFF)
        {
            //Абсолютный номер нового инода (индексация в EXT2 начинается строго с 1)
            uint32_t absolute_inode_no = found_bit + 1 + (g * inodes_per_group);

            //Записываем измененную битовую карту инодов обратно на диск
            int r = ext2_write_block(vol, inode_bitmap_no, bitmap_buf);
            api_ptr->free_ptr(bitmap_buf);
            if (r != FS_OK) return r;

            //Модифицируем счетчики свободных инодов в дескрипторе группы (смещение 14 байт)
            uint16_t *free_inodes_ptr = (uint16_t *)(bg_desc_bytes + 14);
            if (*free_inodes_ptr > 0)
            {
                (*free_inodes_ptr)--;
            }

            //Сохраняем всю обновленную таблицу дескрипторов групп на диск
            uint32_t bgdt_block = (vol->block_size == 1024) ? 2 : 1;
            uint32_t bgdt_lba = vol->partition_start_lba + (bgdt_block * vol->sectors_per_block);
            uint32_t bgdt_size_bytes = vol->groups_count * sizeof(ext2_bg_desc_t);
            uint32_t bgdt_sectors = (bgdt_size_bytes + 512 - 1) / 512;

            r = ext2_disk_write_sectors_via(vol, bgdt_lba, bgdt_sectors, vol->bg_desc_table);
            if (r != FS_OK) return r;

            //Обновляем общий счетчик свободных инодов в суперблоке тома
            if (vol->sb.s_free_inodes_count > 0)
            {
                vol->sb.s_free_inodes_count--;
            }

            uint32_t sb_lba = vol->partition_start_lba + 2;
            uint8_t *sb_save_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
            if (!sb_save_buf) return FS_IO_ERROR;

            r = ext2_disk_read_sectors_via(vol, sb_lba, 2, sb_save_buf);
            if (r != FS_OK)
            {
                api_ptr->free_ptr(sb_save_buf);
                return r;
            }

            memcpy(sb_save_buf, &vol->sb, sizeof(ext2_superblock_t));

            r = ext2_disk_write_sectors_via(vol, sb_lba, 2, sb_save_buf);
            api_ptr->free_ptr(sb_save_buf);
            if (r != FS_OK) return r;

            *out_inode_no = absolute_inode_no;
            return FS_OK;
        }

        api_ptr->free_ptr(bitmap_buf);

        //После всех ретраев карта все равно битая - не притворяемся, что "нет места"
        if (garbage) return FS_IO_ERROR;

        //Группа честно полна - пробуем следующую
    }

    return FS_NO_SPACE;
}





