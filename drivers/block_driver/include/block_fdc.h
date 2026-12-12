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

#ifndef BLOCK_FDC_H
#define BLOCK_FDC_H

#include <stdint.h>
#include <stdbool.h>

// ============================================================
//  Блочное устройство "Дискета" (fd0/fd1) на базе контроллера
//  NEC765/Intel 82077AA.
//  Транспорт повторяет отлаженный FDC-путь fat12_driver (IRQ6 + DMA ch2), но работает
//  поверх реестра block_driver:
//  fat12_driver и ext2_driver видят её как обычное блочное устройство через block->read/write.
// ============================================================

//Floppy Disk Controller ports
#define FDC_DOR                 0x3F2   //Digital Output Register (Write Only)
#define FDC_MSR                 0x3F4   //Main Status Register (Read Only)
#define FDC_FIFO                0x3F5   //Data FIFO / Command Register (R/W)
#define FDC_CCR                 0x3F7   //Configuration Control Register (Write Only, data rate)

//Digital Output Register (DOR) bits
#define FDC_DOR_DRIVE0          0x00
#define FDC_DOR_DRIVE1          0x01
#define FDC_DOR_RESET           0x04
#define FDC_DOR_ENABLE          0x04
#define FDC_DOR_DMA_IRQ         0x08
#define FDC_DOR_MOTOR0          0x10
#define FDC_DOR_MOTOR1          0x20

//Main Status Register (MSR) bits
#define FDC_MSR_BUSY            0x10
#define FDC_MSR_CB              0x10
#define FDC_MSR_NDMA            0x20
#define FDC_MSR_DIO             0x40
#define FDC_MSR_RQM             0x80

//Floppy controller commands (0x40 = MFM mode)
#define FDC_CMD_SPECIFY         0x03
#define FDC_CMD_WRITE_DATA      0x45
#define FDC_CMD_READ_DATA       0x46
#define FDC_CMD_RECALIBRATE     0x07
#define FDC_CMD_SENSE_INTERRUPT 0x08
#define FDC_CMD_SEEK            0x0F

//DMA channel 2 (ISA DMA)
#define DMA_MASK_REG        0x0A
#define DMA_MODE_REG        0x0B
#define DMA_CLEAR_FF_REG    0x0C

#define DMA_CH2_ADDR        0x04
#define DMA_CH2_COUNT       0x05
#define DMA_PAGE_CH2        0x81

#define DMA_MODE_READ       0x04
#define DMA_MODE_WRITE      0x08
#define DMA_MODE_SINGLE     0x40
#define DMA_MODE_CHANNEL2   0x02

//Фиксированный физический буфер DMA канала 2 (16 МБ ISA-лимит не нарушаем).
//Тот же адрес, что использует legacy-путь fat12_driver — конфликтов нет:
//оба транспорта под общим kernel_schedule_lock и одновременно не выполняются
#define FLOPPY_DMA_BUFFER   0x00070000

//Data rate (CCR 0x3F7 / DSR 0x3F4, биты 1:0).
//Кодировка по datasheet NEC765/Intel 82077AA (та же в QEMU):
//  00 = 500 kbps, 01 = 300 kbps, 10 = 250 kbps, 11 = 1 Mbps.
//не инвертировать: 0x02 — это 250K (DD), 0x00 — 500K (HD)
#define FDC_RATE_500K       0x00    //1.2M/1.44M (HD)
#define FDC_RATE_300K       0x01    //PC-8800 (редкость, не используется)
#define FDC_RATE_250K       0x02    //720K/360K/820K (DD)
#define FDC_RATE_1M         0x03    //2.88M (ED)

//Максимум дискет-устройств в block_driver (fd0 + fd1)
#define FLOPPY_MAX_DRIVES   2

//Типы дискет из CMOS (порт 0x70/0x71, байт 0x10, ниббла на привод)
#define CMOS_FLOPPY_NONE        0x00
#define CMOS_FLOPPY_360K_525    0x01
#define CMOS_FLOPPY_1200K_525   0x02
#define CMOS_FLOPPY_720K_35     0x03
#define CMOS_FLOPPY_1440K_35    0x04
#define CMOS_FLOPPY_2880K_35    0x05
#define CMOS_FLOPPY_2880K_35_2  0x06

//Приватное состояние одного дисковода
typedef struct
{
    uint8_t  cmos_type;        //тип из CMOS (1..6)
    uint8_t  fdc_drive;        //физический номер на FDC (0/1)
    uint8_t  fdc_ready;        //1 = контроллер инициализирован, носитель опрошен
    uint8_t  fdc_dead;         //1 = recalibrate провалился, привод не отвечает
    uint8_t  media_detected;   //1 = геометрия уточнена по BPB сектора 0
    uint32_t cylinders;
    uint32_t heads;
    uint32_t sectors_per_track;
    uint32_t sector_count;     //cylinders * heads * sectors_per_track
    uint32_t data_rate;        //FDC_RATE_* для CCR
} floppy_priv_t;

//Ленивая регистрация всех дискет-приводов, найденных по CMOS.
//Определение в block_floppy.c; block_driver.c вызывает из всех
//внешних API-методов (driver_main выполняется до пришивки ядром
//floppy_irq_fired_ptr, поэтому детект нельзя делать там)
void floppy_ensure_init(void);

//Чтение/запись секторов дискеты (обёртки для block_dev_entry_t)
int floppy_read_wrap(void *priv, uint64_t lba, uint32_t count, void *buf);
int floppy_write_wrap(void *priv, uint64_t lba, uint32_t count, const void *buf);

//Транспортный уровень (block_fdc.c)
int  fdc_send_byte(uint8_t value);
int  fdc_receive_byte(uint8_t *value);
int  fdc_wait_irq_async(uint32_t timeout_loops);
int  fdc_reset_controller(void);
int  fdc_recalibrate_drive(uint8_t drive);
int  fdc_read_sector_chs(uint8_t drive, uint32_t data_rate, uint32_t eot,
                         uint32_t cylinder, uint32_t head, uint32_t sector,
                         void *buffer);
int  fdc_write_sector_chs(uint8_t drive, uint32_t data_rate, uint32_t eot,
                          uint32_t cylinder, uint32_t head, uint32_t sector,
                          const void *buffer);

#endif
