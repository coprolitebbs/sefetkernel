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

#include "include/block_driver.h"
#include "include/block_fdc.h"
#include "../../include-kernel/bootinfo.h"
#include "../../include-kernel/block.h"
#include "../../include-kernel/lib.h"
#include "../../include-kernel/ports_io.h"
#include "../../include-kernel/spinlock.h"

block_dev_entry_t devices[MAX_BLOCK_DEVICES];
block_dev_entry_t *devices_ptr;

int devices_count = 0;

ata_priv_t ata_privs[MAX_BLOCK_DEVICES];
ata_priv_t *ata_privs_ptr;

part_priv_t part_privs[MAX_BLOCK_DEVICES];
part_priv_t *part_privs_ptr;

//LE32 из буфера записи раздела MBR/EBR
static uint32_t part_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/*
//Локальный вывод в COM1 (0x3F8) для диагностики скана разделов
static void blk_com_puts(const char *s)
{
    while (*s)
    {
        while (!(inb(0x3F8 + 5) & 0x20)) { }
        outb(0x3F8, (uint8_t)*s++);
    }
}

static void blk_com_puthex32(uint32_t v)
{
    static const char hexdigits[] = "0123456789ABCDEF";
    for (int i = 7; i >= 0; i--)
    {
        char c = hexdigits[(v >> (i * 4)) & 0x0F];
        while (!(inb(0x3F8 + 5) & 0x20)) { }
        outb(0x3F8, (uint8_t)c);
    }
}
*/

//Диагностика ATA: Cтатус и регистр ошибок последней неудачной команды чтения.
//Заполняются в ata_pio_read, печатаются сканом разделов
//err=0x10 (IDNF) - LBA за пределами емкости диска (диск меньше таблицы разделов),
//err=0x04 (ABRT) - команда не поддержана устройством,
//err=0x00 - готовности DRQ так и не дождались (тайм-аут цикла опроса)
static volatile uint8_t ata_diag_status = 0;
static volatile uint8_t ata_diag_error  = 0;

//Устройство начинается с "fd" — дискета (fd0/fd1) или USB-дискета (fduN);
//определение ниже, в блоке реестра
static bool block_dev_is_floppy(const block_dev_entry_t *e);

//Публичная регистрация устройства (используется и USB-стеком);
//определение ниже, в блоке реестра
int block_register_device(const char *name, uint32_t sector_count, uint32_t flags,
                          int (*read_fn)(void*, uint64_t, uint32_t, void*),
                          int (*write_fn)(void*, uint64_t, uint32_t, const void*),
                          void *priv);

//Обёртки чтения/записи раздела: адреса внутри раздела переводятся
//в адреса на диске-родителе прибавлением partition_offset.
//Выход за границы раздела — ошибка (ФС не должна читать чужие секторы)
int part_read_wrap(void *priv, uint64_t lba, uint32_t count, void *buf)
{
    part_priv_t *p = (part_priv_t*)priv;
    if (p->parent_id >= (uint32_t)devices_count) return FS_IO_ERROR;
    block_dev_entry_t *par = &devices_ptr[p->parent_id];
    if (!par->used || !par->read_fn) return FS_IO_ERROR;
    if (lba + count > p->sectors) return FS_IO_ERROR;
    return par->read_fn(par->priv, p->offset + lba, count, buf);
}

int part_write_wrap(void *priv, uint64_t lba, uint32_t count, const void *buf)
{
    part_priv_t *p = (part_priv_t*)priv;
    if (p->parent_id >= (uint32_t)devices_count) return FS_IO_ERROR;
    block_dev_entry_t *par = &devices_ptr[p->parent_id];
    if (!par->used || !par->write_fn) return FS_IO_ERROR;
    if (lba + count > p->sectors) return FS_IO_ERROR;
    return par->write_fn(par->priv, p->offset + lba, count, buf);
}

block_driver_api_t api;
block_driver_api_t *api_ptr;
description_driver_api_t descr_api;

//  ----- внутренние функции  -----
// ATA PIO

void ata_soft_reset(uint16_t base)
{
    //Control-регистр канала: 0x3F6 (primary) или 0x376 (secondary)
    uint16_t ctrl = (base == 0x1F0) ? 0x3F6 : 0x376;
    outb(ctrl, 0x04);                    //SRST=1
    for (int i = 0; i < 8; i++) inb(ctrl);  // ≥ 2×400 ns
    outb(ctrl, 0x00);                    //SRST=0
    uint32_t t = 500000;
    while ((inb(base + 7) & 0x80) && --t);  //ждать BSY=0
}


int ata_identify(uint16_t base, uint8_t slave, uint16_t *out_identify)
{
    //Если канал залип - программный сброс
    uint32_t pre = 500000;
    while ((inb(base + 7) & 0x80) && --pre);
    if (pre == 0) ata_soft_reset(base);

    //Если DRQ=1 (данные от предыдущей команды не вычитаны) - вычитать
    if (inb(base + 7) & 0x08)
    {
        __asm__ __volatile__("cld");
        for (int i = 0; i < 256; i++) inw(base);
    }

    outb(base + 6, (slave ? 0xB0 : 0xA0));
    for (int i = 0; i < 4; i++) inb(base + 7);

    outb(base + 2, 0);
    outb(base + 3, 0);
    outb(base + 4, 0);
    outb(base + 5, 0);

    outb(base + 7, 0xEC); //IDENTIFY DEVICE

    for (int i = 0; i < 4; i++) inb(base + 7);

    uint8_t status = inb(base + 7);
    if (status == 0x00 || status == 0xFF)
    {
        //api_ptr->debug1 = base; api_ptr->debug2 = slave;
        //api_ptr->debug3 = 0x100 + status;    //0x100 = "no drive"
        return FS_IO_ERROR; //no drive
    }

    //BSY=0. Цикл-флаг вместо while(--timeout):
    uint32_t timeout = 500000;
    for (;;)
    {
        uint8_t st = inb(base + 7);
        if (!(st & 0x80)) break;
        if (timeout == 0)
        {
            //api_ptr->debug1 = base; api_ptr->debug2 = slave;
            //api_ptr->debug3 = 0x200;             //"BSY stuck"
            return FS_IO_ERROR;
        }
        timeout--;
    }

    //api_ptr->debug1 = 0;
    //api_ptr->debug2 = 0;
    //api_ptr->debug3 = 0;
    //api_ptr->debug4 = 0;
    uint8_t lba_mid = inb(base + 4);
    uint8_t lba_hi  = inb(base + 5);

    if (lba_mid != 0 || lba_hi != 0)
    {
        //api_ptr->debug1 = base;
        //api_ptr->debug2 = slave;
        //api_ptr->debug3 = lba_mid;
        //api_ptr->debug4 = lba_hi;

        return FS_IO_ERROR;
    }

    //DRQ=1 (данные IDENTIFY готовы)
    timeout = 500000;
    for (;;)
    {
        uint8_t st = inb(base + 7);
        if (st & 0x08) break;
        if (st & 0x01)
        {
            // api_ptr->debug1 = base; api_ptr->debug2 = slave;
            //api_ptr->debug3 = 0x400;             // "ERR after DRQ"
            return FS_IO_ERROR;
        }
        if (timeout == 0)
        {
            //api_ptr->debug1 = base; api_ptr->debug2 = slave;
            //api_ptr->debug3 = 0x300;             // "DRQ timeout"
            return FS_IO_ERROR;
        }
        timeout--;
    }

    for (int i = 0; i < 256; i++)
    {
        out_identify[i] = inw(base);
    }
    return FS_OK;
}

int ata_pio_read(uint16_t base, uint8_t slave, uint32_t lba, uint32_t count, void *buf)
{
    uint16_t *ptr = (uint16_t *)buf;
    for (uint32_t i = 0; i < count; i++)
    {
        outb(base + 6, (slave ? 0xF0 : 0xE0) | (((lba + i) >> 24) & 0x0F));
        inb(base + 7);
        inb(base + 7);
        inb(base + 7);
        inb(base + 7);   //~400 нс перед выдачей команды

        outb(base + 2, 1);
        outb(base + 3, (uint8_t)(lba + i));
        outb(base + 4, (uint8_t)((lba + i) >> 8));
        outb(base + 5, (uint8_t)((lba + i) >> 16));
        outb(base + 7, 0x20);

        //Ждем BSY=0 и DRQ=1. Цикл со счетчиком-флагом
        uint32_t timeout = 500000;
        uint8_t status = 0;
        for (;;)
        {
            status = inb(base + 7);
            if (!(status & 0x80) && (status & 0x08)) break;   //готов: BSY=0, DRQ=1
            if (status & 0x01)
            {
                //ERR: регистр Error (base+1) поясняет причину (IDNF/ABRT/UNC...)
                ata_diag_status = status;
                ata_diag_error  = inb(base + 1);
                return FS_IO_ERROR;                           //ERR - ждать нечего
            }
            if (timeout == 0)
            {
                ata_diag_status = status;
                ata_diag_error  = 0;                          //ERR не было - тайм-аут
                return FS_IO_ERROR;
            }
            timeout--;
        }

        __asm__ __volatile__("cld");
        insw(base, ptr + (i * 256), 256);
    }
    return FS_OK;
}

int ata_pio_write(uint16_t base, uint8_t slave, uint32_t lba, uint32_t count, const void *buf)
{
    const uint16_t *ptr = (const uint16_t *)buf;
    for (uint32_t i = 0; i < count; i++)
    {
        outb(base + 6, (slave ? 0xF0 : 0xE0) | (((lba + i) >> 24) & 0x0F));
        inb(base + 7);
        inb(base + 7);
        inb(base + 7);
        inb(base + 7);

        uint32_t pre = 100000;
        while ((inb(base + 7) & 0x80) && --pre);

        outb(base + 2, 1);
        outb(base + 3, (uint8_t)(lba + i));
        outb(base + 4, (uint8_t)((lba + i) >> 8));
        outb(base + 5, (uint8_t)((lba + i) >> 16));
        outb(base + 7, 0x30);

        //Ожидания готовности - как в ata_pio_read:
        //while(timeout--) на конце уходит в 0xFFFFFFFF
        uint32_t timeout = 500000;
        uint8_t status = 0;
        for (;;)
        {
            status = inb(base + 7);
            if (!(status & 0x80) && (status & 0x08)) break;   //готов: BSY=0, DRQ=1
            if (status & 0x01) return FS_IO_ERROR;            //ERR - ждать нечего
            if (timeout == 0) return FS_IO_ERROR;
            timeout--;
        }

        __asm__ __volatile__("cld");
        outsw(base, ptr + (i * 256), 256);

        timeout = 500000;
        for (;;)
        {
            status = inb(base + 7);
            if (!(status & 0x80)) break;                      //BSY=0 - устройство приняло
            if (status & 0x01) return FS_IO_ERROR;            //ERR - ждать нечего
            if (timeout == 0) return FS_IO_ERROR;
            timeout--;
        }
    }
    return FS_OK;
}

//Атомарность ATA-трансфера (пачка секторов одной команды).
//Длительность: 2 сектора PIO - микросекунды..единицы мс, приемлемо для cli-окна.
static spinlock_t ata_xfer_lock = { 0 };

int ata_read_wrap(void *priv, uint64_t lba, uint32_t count, void *buf)
{
    ata_priv_t *p = (ata_priv_t*)priv;
    if (lba + count > 0xFFFFFFFFull) return FS_IO_ERROR;
    uint32_t efl = spin_lock_irqsave(&ata_xfer_lock);
    int r = ata_pio_read(p->base, p->slave, (uint32_t)lba, count, buf);
    spin_unlock_irqrestore(&ata_xfer_lock, efl);
    return r;
}
int ata_write_wrap(void *priv, uint64_t lba, uint32_t count, const void *buf)
{
    ata_priv_t *p = (ata_priv_t*)priv;
    if (lba + count > 0xFFFFFFFFull) return FS_IO_ERROR;
    uint32_t efl = spin_lock_irqsave(&ata_xfer_lock);
    int r = ata_pio_write(p->base, p->slave, (uint32_t)lba, count, buf);
    spin_unlock_irqrestore(&ata_xfer_lock, efl);
    return r;
}


//Реестр

int register_device(const char *name, uint32_t sector_count,
                    uint16_t base, uint8_t slave, uint32_t flags)
{
    if (devices_count >= MAX_BLOCK_DEVICES) return FS_TOO_MANY;

    int idx = devices_count;

    ata_privs_ptr[idx].base  = base;
    ata_privs_ptr[idx].slave = slave;

    block_dev_entry_t *e = &devices_ptr[idx];
    memset(e, 0, sizeof(*e));
    e->parent_id        = PARENT_NONE;
    e->partition_offset = 0;

    int i = 0;
    while (name[i] && i < 15)
    {
        e->name[i] = name[i];
        i++;
    }
    e->name[i] = '\0';

    e->sector_count = sector_count;
    e->flags        = flags;
    e->read_fn      = ata_read_wrap;
    e->write_fn     = ata_write_wrap;
    e->priv         = &ata_privs_ptr[idx];
    e->used         = true;

    devices_count++;
    return FS_OK;
}

void ata_probe(uint16_t base, uint8_t slave)
{
    uint16_t identify[256];
    if (ata_identify(base, slave, identify) != FS_OK) return;

    //uint32_t lba28 = identify[60] | ((uint32_t)identify[61] << 16);
    //uint32_t lba48_lo = identify[100] | ((uint32_t)identify[101] << 16);
    //uint32_t lba48_hi = identify[102] | ((uint32_t)identify[103] << 16);
    //uint32_t sectors = lba28 ? lba28 : lba48_lo;   // пока LBA28-only
    //uint32_t sectors = identify[60] | ((uint32_t)identify[61] << 16);
    //if (sectors == 0) return;
    uint32_t sectors = identify[60] | ((uint32_t)identify[61] << 16);
    if (sectors == 0)
    {
        //Попробуем LBA48 (пока только для информации)
        uint32_t l48 = identify[100] | ((uint32_t)identify[101] << 16);
        sectors = l48 ? l48 : 0xFFFFFFFF;   // заглушка: "неизвестно, но диск есть"
    }

    char name[8];
    name[0] = 's';
    name[1] = 'd';
    name[2] = (char)('a' + devices_count);
    name[3] = '\0';

    register_device(name, sectors, base, slave, 0);
    // TODO Phase 3: block_scan_partitions(devices_count - 1);
}



//  -----  Внешние функции  -----

int block_read_impl(uint32_t id, uint64_t lba, uint32_t count, void *buf)
{
    floppy_ensure_init();
    if (id >= (uint32_t)devices_count || !devices_ptr[id].used) return FS_IO_ERROR;
    if (!devices_ptr[id].read_fn) return FS_IO_ERROR;
    if (count == 0) return FS_OK;
    return devices_ptr[id].read_fn(devices_ptr[id].priv, lba, count, buf);
}

int block_write_impl(uint32_t id, uint64_t lba, uint32_t count, const void *buf)
{
    floppy_ensure_init();
    if (id >= (uint32_t)devices_count || !devices_ptr[id].used) return FS_IO_ERROR;
    if (!devices_ptr[id].write_fn) return FS_IO_ERROR;
    if (count == 0) return FS_OK;
    if (devices_ptr[id].flags & BLK_READONLY) return FS_ACCESS_DENIED;   //вернули check
    return devices_ptr[id].write_fn(devices_ptr[id].priv, lba, count, buf);
}

int block_get_info(uint32_t id, block_info_t *out)
{
    floppy_ensure_init();
    if (id >= (uint32_t)devices_count || !devices_ptr[id].used) return FS_NOT_FOUND;
    if (!out) return FS_IO_ERROR;

    //memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < sizeof(*out); i++) ((uint8_t*)out)[i] = 0;
    out->id = id;
    int i = 0;
    while (devices_ptr[id].name[i] && i < 15)
    {
        out->name[i] = devices_ptr[id].name[i];
        i++;
    }
    out->name[i]         = '\0';
    out->sector_size     = SECTOR_SIZE;
    out->sector_count    = devices_ptr[id].sector_count;
    out->flags           = devices_ptr[id].flags;
    out->parent_id       = devices_ptr[id].parent_id;
    out->partition_offset= devices_ptr[id].partition_offset;
    return FS_OK;
}

int block_enum_devices(int index, block_info_t *out)
{
    floppy_ensure_init();
    if (index < 0) return FS_NOT_FOUND;
    //Компактное перечисление:
    //index — это порядковый номер среди используемых слотов (дырки от unregister_device пропускаются)
    int seen = 0;
    for (int i = 0; i < devices_count; i++)
    {
        if (!devices_ptr[i].used) continue;
        if (seen == index) return block_get_info((uint32_t)i, out);
        seen++;
    }
    return FS_NOT_FOUND;
}

int block_find_by_name(const char *name, uint32_t *out_id)
{
    floppy_ensure_init();
    if (!name || !out_id) return FS_IO_ERROR;
    for (int i = 0; i < devices_count; i++)
    {
        if (!devices_ptr[i].used) continue;
        if (strcmp(devices_ptr[i].name, name) == 0)
        {
            *out_id = (uint32_t)i;
            return FS_OK;
        }
    }
    return FS_NOT_FOUND;
}

static int block_get_partition(uint32_t disk_id, uint32_t part_num, uint32_t *out_id)
{
    if (!out_id) return FS_IO_ERROR;
    if (disk_id >= (uint32_t)devices_count || !devices_ptr[disk_id].used) return FS_NOT_FOUND;
    //part_num — 1-й, 2-й... дочерний раздел диска (в порядке регистрации)
    uint32_t seen = 0;
    for (int i = 0; i < devices_count; i++)
    {
        if (!devices_ptr[i].used) continue;
        if (devices_ptr[i].parent_id != disk_id) continue;
        seen++;
        if (seen == part_num)
        {
            *out_id = (uint32_t)i;
            return FS_OK;
        }
    }
    return FS_NOT_FOUND;
}

//Регистрация раздела как дочернего блочного устройства.
//Имя: "sda" -> "sda1"/"sda5"; имена с цифрой на конце ("usb0") -> "usb0p1".
//Логические диски нумеруются с 5 (DOS-традиция, как в Linux).
//Границы: Отбраковывается только раздел, чей старт за объявленной ёмкостью диска
static int block_register_partition(uint32_t disk_id, uint32_t num,
                                    uint64_t start_lba, uint32_t count)
{
    if (disk_id >= (uint32_t)devices_count || !devices_ptr[disk_id].used) return FS_NOT_FOUND;
    if (num < 1 || num > 31) return FS_IO_ERROR;
    if (devices_count >= MAX_BLOCK_DEVICES) return FS_TOO_MANY;
    if (count == 0) return FS_IO_ERROR;

    //Имя "sda"+num / "usb0p"+num
    const char *pn = devices_ptr[disk_id].name;
    uint32_t plen = 0;
    while (pn[plen] && plen < 15) plen++;
    bool parent_ends_digit = (plen > 0 && pn[plen - 1] >= '0' && pn[plen - 1] <= '9');

    char name[16];
    uint32_t nl = 0;
    for (uint32_t i = 0; i < plen && nl < 14; i++) name[nl++] = pn[i];
    if (parent_ends_digit && nl < 14) name[nl++] = 'p';
    //номер раздела максимум 2 цифры (num <= 31)
    if (num >= 10 && nl < 14) name[nl++] = (char)('0' + (num / 10) % 10);
    if (nl < 14) name[nl++] = (char)('0' + num % 10);
    name[nl] = '\0';

    //Границы раздела
    /*
    if (start_lba >= devices_ptr[disk_id].sector_count)
    {
        blk_com_puts("[BLK] ");
        blk_com_puts(name);
        blk_com_puts(" start beyond reported capacity, registering anyway\n");
    }
    if (start_lba + count > devices_ptr[disk_id].sector_count)
    {
        //Хвост раздела за объявленной диску ёмкостью - регистрируем и его:
        //Так бывает при несовпадении геометрии носителя и таблицы разделов.
        blk_com_puts("[BLK] ");
        blk_com_puts(name);
        blk_com_puts(" end beyond reported capacity, registering anyway\n");
    }
    */

    //Повторный скан: Раздел с таким именем уже зарегистрирован — пропустить
    for (int i = 0; i < devices_count; i++)
    {
        if (devices_ptr[i].used && strcmp(devices_ptr[i].name, name) == 0) return FS_OK;
    }

    //Свободный слот частных данных раздела
    int ps = -1;
    for (int i = 0; i < MAX_BLOCK_DEVICES; i++)
    {
        if (!part_privs_ptr[i].sectors) { ps = i; break; }
    }
    if (ps == -1) return FS_TOO_MANY;
    part_privs_ptr[ps].parent_id = disk_id;
    part_privs_ptr[ps].offset    = start_lba;
    part_privs_ptr[ps].sectors   = count;

    uint32_t flags = BLK_PARTITION;
    if (devices_ptr[disk_id].flags & BLK_READONLY) flags |= BLK_READONLY;

    int idx = block_register_device(name, count, flags,
                                    part_read_wrap, part_write_wrap,
                                    &part_privs_ptr[ps]);
    if (idx >= 0)
    {
        devices_ptr[idx].parent_id        = disk_id;
        devices_ptr[idx].partition_offset = start_lba;
    }
    return idx;
}

//Скан MBR:
//Первичные разделы + цепочка EBR (логические диски в extended).
//Диск без таблицы разделов (сигнатура 55AA отсутствует) — не ошибка:
//корневая ФС обычно лежит на голом диске со смещением, её находит ext2-скан.
//Дискеты не сканируются: у FAT12-загрузочного сектора та же сигнатура 55AA,
//а байты 446+ — код загрузчика, парсить их как записи разделов нельзя
int block_scan_partitions(uint32_t disk_id)
{
    if (disk_id >= (uint32_t)devices_count || !devices_ptr[disk_id].used) return FS_NOT_FOUND;
    block_dev_entry_t *d = &devices_ptr[disk_id];
    if (!d->read_fn) return FS_IO_ERROR;
    if (d->flags & BLK_PARTITION) return FS_OK;   //разделы не сканируем
    if (block_dev_is_floppy(d)) return FS_OK;    //fd0/fd1/fdu0 — цельные устройства

    uint8_t sec[SECTOR_SIZE];
    if (d->read_fn(d->priv, 0, 1, sec) != FS_OK)
    {
        /*blk_com_puts("[BLK] scan ");
        blk_com_puts(d->name);
        blk_com_puts(": MBR read error (ata status=");
        blk_com_puthex32(ata_diag_status);
        blk_com_puts(" err=");
        blk_com_puthex32(ata_diag_error);
        blk_com_puts(")\n");
        */
        return FS_IO_ERROR;
    }
    if (sec[510] != 0x55 || sec[511] != 0xAA) return FS_OK;   //таблицы нет

    uint64_t ext_start = 0;
    bool has_ext = false;
    for (int i = 0; i < 4; i++)
    {
        const uint8_t *e = sec + 446 + i * 16;
        uint8_t  type  = e[4];
        uint32_t start = part_le32(e + 8);
        uint32_t count = part_le32(e + 12);
        if (type == 0x00 || count == 0) continue;
        if (type == 0x05 || type == 0x0F || type == 0x85)
        {
            //extended-контейнер: Логические диски ищем в цепочке EBR
            ext_start = start;
            has_ext = true;
            continue;
        }
        block_register_partition(disk_id, (uint32_t)(i + 1), start, count);
    }

    if (!has_ext) return FS_OK;

    //Емкость диска по IDENTIFY (word 60/61) - база для классификации отказов ниже
    uint32_t cap = devices_ptr[disk_id].sector_count;

    //Цепочка EBR:
    //запись 0 — логический диск (старт относительно этого EBR),
    //запись 1 — следующий EBR (старт относительно начала extended)
    uint64_t ebr_lba = ext_start;
    uint32_t logical = 5;
    for (int chain = 0; chain < 32 && logical <= 31; chain++)
    {
        //EBR за объявленной емкостью диска: диск в конфигурации машины/эмулятора
        //меньше таблицы разделов (так бывает, когда образ пересоздают больше,
        //а диск в настройках остается старым). Команду можно не посылать -
        //устройство ответит IDNF, логические разделы все равно недостижимы
        if (ebr_lba >= cap)
        {
            /*blk_com_puts("[BLK] scan ");
            blk_com_puts(d->name);
            blk_com_puts(": EBR at LBA ");
            blk_com_puthex32((uint32_t)ebr_lba);
            blk_com_puts(" beyond drive capacity ");
            blk_com_puthex32(cap);
            blk_com_puts(" sectors - drive smaller than partition table\n");
            */
            break;
        }
        //Обрыв цепочки
        if (d->read_fn(d->priv, ebr_lba, 1, sec) != FS_OK)
        {
            /*blk_com_puts("[BLK] scan ");
            blk_com_puts(d->name);
            blk_com_puts(": EBR read error at LBA ");
            blk_com_puthex32((uint32_t)ebr_lba);
            blk_com_puts(" (ata status=");
            blk_com_puthex32(ata_diag_status);
            blk_com_puts(" err=");
            blk_com_puthex32(ata_diag_error);
            blk_com_puts(") - logical partitions lost\n");
            */
            break;
        }
        if (sec[510] != 0x55 || sec[511] != 0xAA)
        {
            /*blk_com_puts("[BLK] scan ");
            blk_com_puts(d->name);
            blk_com_puts(": EBR signature missing at LBA ");
            blk_com_puthex32((uint32_t)ebr_lba);
            blk_com_puts(" (drive capacity ");
            blk_com_puthex32(cap);
            blk_com_puts(") - logical partitions lost\n");
            */
            break;
        }

        const uint8_t *e0 = sec + 446;
        const uint8_t *e1 = sec + 446 + 16;
        uint8_t  t0 = e0[4];
        uint32_t s0 = part_le32(e0 + 8);
        uint32_t c0 = part_le32(e0 + 12);
        if (t0 != 0x00 && c0 != 0 && t0 != 0x05 && t0 != 0x0F && t0 != 0x85)
        {
            block_register_partition(disk_id, logical, ebr_lba + s0, c0);
            logical++;
        }

        uint8_t  t1 = e1[4];
        uint32_t s1 = part_le32(e1 + 8);
        uint32_t c1 = part_le32(e1 + 12);
        if ((t1 == 0x05 || t1 == 0x0F || t1 == 0x85) && c1 != 0)
        {
            ebr_lba = ext_start + s1;
        }
        else break;
    }
    return FS_OK;
}

//Устройство начинается с "fd" — физическая дискета (fd0/fd1) или USB-дискета (fduN)
static bool block_dev_is_floppy(const block_dev_entry_t *e)
{
    return e->name[0] == 'f' && e->name[1] == 'd';
}

int block_resolve_boot_drive(uint32_t bios_drive, uint32_t *out_id)
{
    floppy_ensure_init();
    if (!out_id) return FS_IO_ERROR;

    //Дискеты:
    //BIOS 0x00 (A:), 0x01 (B:).
    //Приоритет — физический FDC-привод (fd0/fd1), затем USB-дискета (fduN):
    //BIOS int13 0x00 по традиции — привод на контроллере FDC.
    //Если ни того, ни другого нет — FS_NOT_FOUND, vfs переберёт устройства сам
    if (bios_drive < 0x80)
    {
        for (int pass = 0; pass < 2; pass++)
        {
            for (int i = 0; i < devices_count; i++)
            {
                block_dev_entry_t *e = &devices_ptr[i];
                if (!e->used || !block_dev_is_floppy(e)) continue;
                bool is_usb_floppy = (e->name[2] == 'u');
                if ((pass == 0 && !is_usb_floppy) || (pass == 1 && is_usb_floppy))
                {
                    *out_id = (uint32_t)i;
                    return FS_OK;
                }
            }
        }
        return FS_NOT_FOUND;
    }

    //Жёсткие диски/флешки:
    //BIOS 0x80+N — N-е устройство не-дискета.
    //Разделы (BLK_PARTITION) дисками не считаются — иначе они сдвигали бы
    //номер BIOS-диска (sda1/sda5 перехватили бы boot 0x81 у sdb)
    int nth = 0;
    int first_non_floppy = -1;
    for (int i = 0; i < devices_count; i++)
    {
        block_dev_entry_t *e = &devices_ptr[i];
        if (!e->used || block_dev_is_floppy(e)) continue;
        if (e->flags & BLK_PARTITION) continue;
        if (first_non_floppy < 0) first_non_floppy = i;
        if (nth == (int)(bios_drive - 0x80))
        {
            *out_id = (uint32_t)i;
            return FS_OK;
        }
        nth++;
    }

    //BIOS-порядок разошёлся с порядком реестра (типично при boot с USB, когда ATA-дисков меньше,
    //чем BIOS-дисков):
    //Возвращаем первое не-дискетное устройство — vfs всё равно валидирует ФС при mount
    if (first_non_floppy >= 0)
    {
        *out_id = (uint32_t)first_non_floppy;
        return FS_OK;
    }
    return FS_NOT_FOUND;
}


int block_register_device(const char *name, uint32_t sector_count, uint32_t flags,
                          int (*read_fn)(void*, uint64_t, uint32_t, void*),
                          int (*write_fn)(void*, uint64_t, uint32_t, const void*),
                          void *priv)
{
    floppy_ensure_init();
    if (!name || !read_fn) return FS_IO_ERROR;
    if (devices_count >= MAX_BLOCK_DEVICES) return FS_TOO_MANY;

    int idx = devices_count;
    block_dev_entry_t *e = &devices_ptr[idx];
    memset(e, 0, sizeof(*e));
    e->parent_id        = PARENT_NONE;
    e->partition_offset = 0;

    int i = 0;
    while (name[i] && i < 15)
    {
        e->name[i] = name[i];
        i++;
    }
    e->name[i] = '\0';

    e->sector_count = sector_count;
    e->flags        = flags;
    e->read_fn      = read_fn;
    e->write_fn     = write_fn;
    e->priv         = priv;
    e->used         = true;
    devices_count++;
    if (api_ptr) api_ptr->enabled = true;
    return idx;   //валидный id >= 0
}

//Снять устройство с регистрации (USB-hotplug). id остаётся за слотом:
//все последующие read/write/get_info по нему возвращают ошибку,
//enum_devices дырку пропускает. Повторная register_device создаёт новый id
int block_unregister_device(uint32_t id)
{
    floppy_ensure_init();
    if (id >= (uint32_t)devices_count || !devices_ptr[id].used) return FS_IO_ERROR;
    devices_ptr[id].used = false;
    return FS_OK;
}


void block_init(struct boot_info *boot)
{
    (void)boot;
    for (int i = 0; i < MAX_BLOCK_DEVICES; i++) devices_ptr[i].used = false;
    devices_count = 0;

    ata_probe(0x1F0, 0); //primary master
    ata_probe(0x1F0, 1); //primary slave
    ata_probe(0x170, 0); //secondary master
    ata_probe(0x170, 1); //secondary slave

    //Разделы найденных ATA-дисков: sda1.. (первичные) и sda5.. (логические в extended).
    //Диск без MBR остаётся цельным устройством — так монтируется корневая ФС.
    //Дискеты регистрируются лениво и скан не проходят.
    //Граница фиксируется до скана: Разделы регистрируются в реестр в процессе
    int n_scan = devices_count;
    for (int i = 0; i < n_scan; i++)
    {
        block_scan_partitions((uint32_t)i);
    }

    //Блочное устройство "Дискета" (fd0/fd1) регистрируется лениво —
    //floppy_ensure_init() из внешних API-методов:
    //driver_main выполняется до пришивки ядром floppy_irq_fired_ptr/schedule_lock_ptr.
    //Регистрация fd идёт после ATA, чтобы не сдвинуть sda-индексы;
    //resolve_boot_drive для дискет ищет устройства по имени fd*,
    //для дисков — пропускает их
}






void driver_main(struct boot_info *boot)
{

    api_ptr = &api;

    devices_ptr = devices;
    ata_privs_ptr = ata_privs;
    part_privs_ptr = part_privs;

    block_init(boot);

    description_driver_api_t *descr_api_ptr = &descr_api;
    descr_api_ptr->type = DESCR_BLOCKDEVICE_DRIVER;

    api_ptr->version             = 1;
    api_ptr->enabled             = (devices_count > 0);
    api_ptr->read                = block_read_impl;
    api_ptr->write               = block_write_impl;
    api_ptr->get_info            = block_get_info;
    api_ptr->enum_devices        = block_enum_devices;
    api_ptr->find_by_name        = block_find_by_name;
    api_ptr->get_partition       = block_get_partition;
    api_ptr->scan_partitions     = block_scan_partitions;
    api_ptr->resolve_boot_drive  = block_resolve_boot_drive;
    api_ptr->register_device     = block_register_device;
    api_ptr->unregister_device   = block_unregister_device;

    descr_api_ptr->struct_ptr = (void *)&api;

    //api_ptr->debug1 = 10;

}


description_driver_api_t *driver_get_api(void)
{
    return &descr_api;
}



