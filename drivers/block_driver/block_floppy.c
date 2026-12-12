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

//Блочное устройство "Дискета" для block_driver.
//
//Детект привода — по CMOS (порт 0x70/0x71, байт 0x10):

//ниббла на привод:
// 1=360K 5.25",
// 2=1.2M 5.25",
// 3=720K 3.5",
// 4=1.44M 3.5",
// 5/6=2.88M 3.5".

//CMOS описывает привод, а не носитель:
//В приводе 1.44M может лежать дискета 720K. Поэтому при первом доступе к диску контроллер
//инициализируется, сектор 0 читается и геометрия уточняется по BPB
//(heads/sectors_per_track/total), а data rate в CCR выставляется под
//фактический формат. Для DD-носителя в HD-приводе выполняется повторная
//попытка чтения на 250 kbps.
//
//Регистрация устройств (fd0/fd1) мгновенная и не трогает FDC вообще:
//сброс контроллера + спин мотора стоят ~секунды, и платить их на каждой
//загрузке (в том числе с CF/USB) незачем. Тяжёлая инициализация
//откладывается на первый реальный read/write дискеты.
//
//fat12_driver видит "Дискету" как обычное блочное устройство
//(fd0/fd1) через api->block->read/write и не знает о подмене
//транспорта — FDC это или USB (см. usb_driver, устройство fduN).

#include "include/block_driver.h"
#include "include/block_fdc.h"
#include "../include_drivers/drv_format.h"
#include "../../include-kernel/lib.h"
#include "../../include-kernel/ports_io.h"

extern block_driver_api_t *api_ptr;
extern block_dev_entry_t *devices_ptr;
extern int devices_count;
extern int block_register_device(const char *name, uint32_t sector_count, uint32_t flags,
                                 int (*read_fn)(void*, uint64_t, uint32_t, void*),
                                 int (*write_fn)(void*, uint64_t, uint32_t, const void*),
                                 void *priv);

//================= состояние =================

static floppy_priv_t floppy_privs[FLOPPY_MAX_DRIVES];

//Ленивая регистрация:
//driver_main() block-драйвера выполняется внутри
//load_driver_elf_mem, до того как ядро пришьёт floppy_irq_fired_ptr /
//schedule_lock_ptr (use_drivers.c делает это сразу после загрузки модуля и первым делом
//зовёт get_info(0)). Поэтому детект дискет выполняется при первом обращении к любому
//внешнему методу block API — к этому моменту указатели уже пришиты
static int floppy_init_done = 0;

static int floppy_register_drivers(void);

void floppy_ensure_init(void)
{
    if (floppy_init_done) return;
    floppy_init_done = 1;
    floppy_register_drivers();
}

//================= геометрия =================

//Пресет привода по типу из CMOS
static void floppy_preset_from_cmos(floppy_priv_t *p, uint8_t cmos_type)
{
    p->cmos_type = cmos_type;
    switch (cmos_type)
    {
    case CMOS_FLOPPY_360K_525:
        p->cylinders = 40;
        p->heads = 2;
        p->sectors_per_track = 9;
        p->data_rate = FDC_RATE_250K;
        break;
    case CMOS_FLOPPY_1200K_525:
        p->cylinders = 80;
        p->heads = 2;
        p->sectors_per_track = 15;
        p->data_rate = FDC_RATE_500K;
        break;
    case CMOS_FLOPPY_720K_35:
        p->cylinders = 80;
        p->heads = 2;
        p->sectors_per_track = 9;
        p->data_rate = FDC_RATE_250K;
        break;
    case CMOS_FLOPPY_2880K_35:
    case CMOS_FLOPPY_2880K_35_2:
        p->cylinders = 80;
        p->heads = 2;
        p->sectors_per_track = 36;
        p->data_rate = FDC_RATE_1M;
        break;
    case CMOS_FLOPPY_1440K_35:
    default:
        //Ноль сюда не доходит (отсекается раньше), 1.44M — самый частый случай
        p->cylinders = 80;
        p->heads = 2;
        p->sectors_per_track = 18;
        p->data_rate = FDC_RATE_500K;
        break;
    }
    p->sector_count = p->cylinders * p->heads * p->sectors_per_track;
}

//Data rate под фактическую плотность носителя (по числу секторов на дорожку)
static uint32_t floppy_rate_for_spt(uint32_t spt)
{
    if (spt <= 10)  return FDC_RATE_250K;   //DD: 720K/360K/820K
    if (spt <= 21)  return FDC_RATE_500K;   //HD: 1.2M/1.44M
    return FDC_RATE_1M;                     //ED: 2.88M
}

//Чтение сектора 0 при заданном data rate. Возвращает FS_OK при успехе,
//buf заполняется 512 байтами.
//Геометрия на результат не влияет:
//LBA 0 всегда C0/H0/S1
static int floppy_probe_sector0(floppy_priv_t *p, uint32_t rate, void *buf)
{
    return fdc_read_sector_chs(p->fdc_drive, rate, (uint8_t)p->sectors_per_track,
                               0, 0, 1, buf);
}

//Уточнение геометрии по BPB сектора 0 (512 байт уже в buf).
//Возвращает true, если BPB похож на правду и геометрия обновлена
static bool floppy_refine_geometry(floppy_priv_t *p, const uint8_t *buf)
{
    uint16_t bps = (uint16_t)(buf[0x0B] | ((uint16_t)buf[0x0C] << 8));
    uint16_t spt = (uint16_t)(buf[0x18] | ((uint16_t)buf[0x19] << 8));
    uint16_t heads = (uint16_t)(buf[0x1A] | ((uint16_t)buf[0x1B] << 8));
    uint16_t total16 = (uint16_t)(buf[0x13] | ((uint16_t)buf[0x14] << 8));
    uint32_t total32 = total16 ? total16
                       : (uint32_t)buf[0x20] | ((uint32_t)buf[0x21] << 8) |
                       ((uint32_t)buf[0x22] << 16) | ((uint32_t)buf[0x23] << 24);

    if (bps != 512) return false;
    if (spt < 8 || spt > 36) return false;
    if (heads == 0 || heads > 2) return false;
    if (total32 < 400) return false;

    //Носитель не может быть больше физического привода
    uint32_t capacity = p->cylinders * p->heads * p->sectors_per_track;
    if (total32 > capacity) return false;

    p->heads = heads;
    p->sectors_per_track = spt;
    p->data_rate = floppy_rate_for_spt(spt);
    p->sector_count = total32;
    //Цилиндры — из фактического объёма носителя
    uint32_t per_cyl = heads * spt;
    p->cylinders = (total32 + per_cyl - 1) / per_cyl;
    return true;
}

//Синхронизировать уточнённый объём носителя в записи реестра block_driver
static void floppy_update_entry_sector_count(floppy_priv_t *p)
{
    for (int i = 0; i < devices_count; i++)
    {
        if (devices_ptr[i].used && devices_ptr[i].priv == p)
        {
            devices_ptr[i].sector_count = p->sector_count;
            return;
        }
    }
}

//Инициализация при первом доступе к диску:
//сброс контроллера (один раз на шину), рекалибровка привода,
//детект носителя и уточнение геометрии по BPB
static int floppy_ensure_media(floppy_priv_t *p)
{
    if (p->fdc_ready) return FS_OK;

    //Установка флага мёртвого контроллера: Чтобы не дёргать сброс на каждый запрос,
    //иначе читатель дискеты будет вешать систему на секунды
    static int controller_ready = 0;    //0=не пробовали, 1=ок, 2=мёртв
    if (controller_ready == 0)
    {
        if (fdc_reset_controller() != FS_OK)
        {
            controller_ready = 2;
            return FS_IO_ERROR;
        }
        controller_ready = 1;
    }
    else if (controller_ready == 2)
    {
        return FS_IO_ERROR;
    }

    if (p->fdc_dead) return FS_IO_ERROR;
    if (fdc_recalibrate_drive(p->fdc_drive) != FS_OK)
    {
        //Привод не отвечает (отсутствует, несмотря на CMOS) — запоминаем,
        //последующие обращения будут падать быстро
        p->fdc_dead = 1;
        return FS_IO_ERROR;
    }

    //Проба носителя: rate привода по CMOS, затем (для HD/ED-приводов) DD-rate
    uint8_t probe[512] __attribute__((aligned(4)));
    bool can_read_dd = (p->cmos_type == CMOS_FLOPPY_1200K_525 ||
                        p->cmos_type == CMOS_FLOPPY_1440K_35 ||
                        p->cmos_type == CMOS_FLOPPY_2880K_35 ||
                        p->cmos_type == CMOS_FLOPPY_2880K_35_2);

    bool media_ok = false;
    if (floppy_probe_sector0(p, p->data_rate, probe) == FS_OK)
    {
        media_ok = true;
    }
    else if (can_read_dd)
    {
        //Вероятно, в HD-приводе лежит дискета 720K/360K: пробуем 250 kbps
        if (floppy_probe_sector0(p, FDC_RATE_250K, probe) == FS_OK)
        {
            media_ok = true;
        }
    }

    if (media_ok && floppy_refine_geometry(p, probe))
    {
        p->media_detected = 1;
        floppy_update_entry_sector_count(p);
    }

    //fdc_ready ставим даже без носителя: Привод жив, ошибки чтения носителя дальше отдаёт
    //сам транспорт (чтобы не гонять сброс FDC на каждый запрос при отсутствующей дискете)
    p->fdc_ready = 1;
    return FS_OK;
}

//================= обёртки I/O =================

static void floppy_lba_to_chs(const floppy_priv_t *p, uint32_t lba,
                              uint32_t *cylinder, uint32_t *head, uint32_t *sector)
{
    uint32_t spt = p->sectors_per_track;
    uint32_t heads = p->heads;
    *cylinder = lba / (heads * spt);
    uint32_t tmp = lba % (heads * spt);
    *head = tmp / spt;
    *sector = (tmp % spt) + 1;
}

int floppy_read_wrap(void *priv, uint64_t lba, uint32_t count, void *buf)
{
    floppy_priv_t *p = (floppy_priv_t *)priv;
    if (!p || !buf) return FS_IO_ERROR;
    if (count == 0) return FS_OK;

    int r = floppy_ensure_media(p);
    if (r != FS_OK) return r;
    if (lba + count > p->sector_count) return FS_IO_ERROR;

    uint8_t *dst = (uint8_t *)buf;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t cylinder, head, sector;
        floppy_lba_to_chs(p, (uint32_t)(lba + i), &cylinder, &head, &sector);
        r = fdc_read_sector_chs(p->fdc_drive, p->data_rate,
                                (uint8_t)p->sectors_per_track,
                                cylinder, head, sector,
                                dst + i * 512);
        if (r != FS_OK) return r;
    }
    return FS_OK;
}

int floppy_write_wrap(void *priv, uint64_t lba, uint32_t count, const void *buf)
{
    floppy_priv_t *p = (floppy_priv_t *)priv;
    if (!p || !buf) return FS_IO_ERROR;
    if (count == 0) return FS_OK;

    int r = floppy_ensure_media(p);
    if (r != FS_OK) return r;
    if (lba + count > p->sector_count) return FS_IO_ERROR;

    const uint8_t *src = (const uint8_t *)buf;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t cylinder, head, sector;
        floppy_lba_to_chs(p, (uint32_t)(lba + i), &cylinder, &head, &sector);
        r = fdc_write_sector_chs(p->fdc_drive, p->data_rate,
                                 (uint8_t)p->sectors_per_track,
                                 cylinder, head, sector,
                                 src + i * 512);
        if (r != FS_OK) return r;
    }
    return FS_OK;
}

//================= CMOS =================

static uint8_t cmos_read_byte(uint8_t offset)
{
    outb(0x70, offset);
    return inb(0x71);
}

//================= регистрация =================

//Регистрация одного привода по CMOS (мгновенно, без обращений к FDC).
//Возвращает 1 если привод есть, 0 если нет
static int floppy_detect_and_register(uint8_t fdc_drive, uint8_t cmos_type, const char *name)
{
    if (cmos_type == CMOS_FLOPPY_NONE) return 0;

    floppy_priv_t *p = &floppy_privs[fdc_drive];
    memset(p, 0, sizeof(*p));
    floppy_preset_from_cmos(p, cmos_type);
    p->fdc_drive = fdc_drive;

    //Объём и геометрия — пресет CMOS; при первом read/write
    //floppy_ensure_media() уточнит их по BPB вставленной дискеты
    block_register_device(name, p->sector_count, BLK_REMOVABLE,
                          floppy_read_wrap, floppy_write_wrap, p);
    return 1;
}

static int floppy_register_drivers(void)
{
    //Без ядрового флага IRQ6 FDC-транспорт неработоспособен — не регистрируем
    if (!api_ptr->floppy_irq_fired_ptr) return 0;

    //CMOS-байт 0x10: старший ниббл — привод A (fdc drive 0), младший — B (fdc drive 1)
    uint8_t type_byte = cmos_read_byte(0x10);
    uint8_t type_a = (type_byte >> 4) & 0x0F;
    uint8_t type_b = type_byte & 0x0F;

    int found = 0;
    found += floppy_detect_and_register(0, type_a, "fd0");
    found += floppy_detect_and_register(1, type_b, "fd1");
    return found;
}
