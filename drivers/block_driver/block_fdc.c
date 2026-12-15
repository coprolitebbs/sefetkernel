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

//Транспортный уровень блочного устройства «Дискета».
//Логика (IRQ6 + DMA ch2 + SPECIFY/SEEK/READ/WRITE) перенесена из
//отлаженного FDC-пути fat12_driver (fat12_fdc.c / fat12_dma.c) с двумя
//отличиями: диск может быть 0/1 (не только A:) и data rate выставляется
//в CCR под конкретный формат носителя (720K vs 1.44M и т.п.)

#include "include/block_fdc.h"
#include "../include_drivers/drv_format.h"
#include "../../include-kernel/lib.h"
#include "../../include-kernel/ports_io.h"

//API block-драйвера (объявлен в block_driver.c)
extern block_driver_api_t *api_ptr;

//================= блокировка планировщика =================

static uint8_t fdc_ksl_we = 0;

static void fdc_lock_sched(void)
{
    if (api_ptr && api_ptr->schedule_lock_ptr &&
            *(volatile uint8_t *)api_ptr->schedule_lock_ptr == 0)
    {
        *(volatile uint8_t *)api_ptr->schedule_lock_ptr = 1;
        fdc_ksl_we = 1;
    }
}

static void fdc_unlock_sched(void)
{
    if (api_ptr && api_ptr->schedule_lock_ptr && fdc_ksl_we)
    {
        *(volatile uint8_t *)api_ptr->schedule_lock_ptr = 0;
        fdc_ksl_we = 0;
    }
}

//================= DMA канал 2 =================

static int dma_floppy_setup(uint32_t buffer, uint16_t size, bool write)
{
    if (size == 0 || size > 65536) return FS_IO_ERROR;

    //Запрещаем канал 2
    outb(DMA_MASK_REG, 0x06);
    //Сбрасываем flip-flop
    outb(DMA_CLEAR_FF_REG, 0);
    //Адрес (младший, затем старший) + page (A16..A23)
    outb(DMA_CH2_ADDR, (uint8_t)(buffer & 0xFF));
    outb(DMA_CH2_ADDR, (uint8_t)((buffer >> 8) & 0xFF));
    outb(DMA_PAGE_CH2, (uint8_t)((buffer >> 16) & 0xFF));
    //Снова сбрасываем flip-flop
    outb(DMA_CLEAR_FF_REG, 0);
    //count = количество байт - 1
    uint16_t val = size - 1;
    outb(DMA_CH2_COUNT, (uint8_t)(val & 0xFF));
    outb(DMA_CH2_COUNT, (uint8_t)((val >> 8) & 0xFF));
    //Режим: single transfer, address increment, channel 2
    //0x46 = чтение устройство -> память, 0x4A = запись память -> устройство
    outb(DMA_MODE_REG, write ? 0x4A : 0x46);
    //Разрешаем канал 2
    outb(DMA_MASK_REG, 0x02);
    return FS_OK;
}

//================= базовые операции FDC =================

//Ожидание завершения асинхронной операции (IRQ6 или готовность MSR)
int fdc_wait_irq_async(uint32_t timeout_loops)
{
    if (!api_ptr->floppy_irq_fired_ptr) return FS_IO_ERROR;
    volatile uint32_t loops = timeout_loops;
    while (loops--)
    {
        if (*(volatile uint8_t *)api_ptr->floppy_irq_fired_ptr == 1)
        {
            *(volatile uint8_t *)api_ptr->floppy_irq_fired_ptr = 0;
            return FS_OK;
        }

        uint8_t msr = inb(FDC_MSR);
        if ((msr & FDC_MSR_RQM) && (msr & FDC_MSR_DIO))
        {
            *(volatile uint8_t *)api_ptr->floppy_irq_fired_ptr = 0;
            return FS_OK;
        }
        if (!(msr & FDC_MSR_BUSY))
        {
            *(volatile uint8_t *)api_ptr->floppy_irq_fired_ptr = 0;
            return FS_OK;
        }

        //небольшая пауза, чтобы не забивать шину
        asm volatile("pause");
    }
    return FS_IO_ERROR;
}

int fdc_send_byte(uint8_t value)
{
    uint32_t timeout = 1000000;
    while (timeout--)
    {
        uint8_t msr = inb(FDC_MSR);
        if ((msr & FDC_MSR_RQM) && !(msr & FDC_MSR_DIO))
        {
            outb(FDC_FIFO, value);
            return FS_OK;
        }
    }
    return FS_IO_ERROR;
}

int fdc_receive_byte(uint8_t *value)
{
    uint32_t timeout = 1000000;
    while (timeout--)
    {
        uint8_t msr = inb(FDC_MSR);
        //Ждем, пока контроллер будет готов (RQM = 1) и направление данных к процессору (DIO = 1)
        if ((msr & FDC_MSR_RQM) && (msr & FDC_MSR_DIO))
        {
            *value = inb(FDC_FIFO);
            return FS_OK;
        }
    }
    return FS_IO_ERROR;
}

static int fdc_sense_interrupt(uint8_t *st0, uint8_t *cylinder)
{
    if (fdc_send_byte(FDC_CMD_SENSE_INTERRUPT) != FS_OK) return FS_IO_ERROR;
    if (fdc_receive_byte(st0) != FS_OK) return FS_IO_ERROR;
    if (fdc_receive_byte(cylinder) != FS_OK) return FS_IO_ERROR;
    return FS_OK;
}

//Сброс контроллера + RECALIBRATE указанного привода
int fdc_reset_controller(void)
{
    uint8_t st0, cylinder;
    int result = FS_IO_ERROR;

    fdc_lock_sched();

    //Reset-импульс. Держим RESET# в низком уровне >= 100 us;
    //2M nop ≈ 4–40 ms в зависимости от CPU, с запасом покрывает спеку
    outb(FDC_DOR, 0x00);
    for (volatile int i = 0; i < 2000000; i++) asm volatile("nop");

    //Отпускаем reset, сразу включаем IRQ и мотор. Мотор нужен до RECALIBRATE,
    //иначе SEEK не выполнится
    if (api_ptr->floppy_irq_fired_ptr)
        *(volatile uint8_t *)api_ptr->floppy_irq_fired_ptr = 0;
    outb(FDC_DOR, FDC_DOR_RESET | FDC_DOR_DMA_IRQ | FDC_DOR_MOTOR0);

    //Ждём IRQ6 о завершении reset (~100 us после release)
    if (fdc_wait_irq_async(40000000) != FS_OK) goto out;

    //Чистим очередь статусов FDC (4x SENSE_INTERRUPT, как в даташите)
    for (int i = 0; i < 4; i++)
    {
        if (fdc_send_byte(FDC_CMD_SENSE_INTERRUPT) != FS_OK) break;
        if (fdc_receive_byte(&st0) != FS_OK) break;
        if (fdc_receive_byte(&cylinder) != FS_OK) break;
    }

    //Спин-ап диска: 300–500 ms для 3.5". На быстрых CPU 200M итераций
    //~200–600 ms на реальном железе
    for (volatile int delay = 0; delay < 200000000; delay++) asm volatile("nop");

    result = FS_OK;
out:
    fdc_unlock_sched();
    return result;
}

int fdc_recalibrate_drive(uint8_t drive)
{
    uint8_t st0, cylinder;
    int result = FS_IO_ERROR;

    fdc_lock_sched();

    if (api_ptr->floppy_irq_fired_ptr)
        *(volatile uint8_t *)api_ptr->floppy_irq_fired_ptr = 0;

    if (fdc_send_byte(FDC_CMD_RECALIBRATE) != FS_OK) goto out;
    if (fdc_send_byte(drive) != FS_OK) goto out;
    if (fdc_wait_irq_async(40000000) != FS_OK) goto out;
    if (fdc_sense_interrupt(&st0, &cylinder) != FS_OK) goto out;
    if (cylinder != 0) goto out;

    result = FS_OK;
out:
    fdc_unlock_sched();
    return result;
}

//Motor + DOR для конкретного привода
static void fdc_motor_on(uint8_t drive)
{
    uint8_t dor = FDC_DOR_RESET | FDC_DOR_DMA_IRQ;
    dor |= (drive == 1) ? (FDC_DOR_MOTOR1 | FDC_DOR_DRIVE1)
           : (FDC_DOR_MOTOR0 | FDC_DOR_DRIVE0);
    outb(FDC_DOR, dor);
}

//================= чтение/запись сектора =================

//Чтение одного сектора 512 байт в buffer через DMA
int fdc_read_sector_chs(uint8_t drive, uint32_t data_rate, uint32_t eot,
                        uint32_t cylinder, uint32_t head, uint32_t sector,
                        void *buffer)
{
    uint8_t st0, st1, st2, c, h, r, n;
    uint8_t seek_st0, seek_cyl;

    if (!buffer) return FS_IO_ERROR;

    int result = FS_IO_ERROR;

    fdc_lock_sched();

    //Data rate под формат носителя (720K требует 250 kbps в 1.44M-приводе)
    outb(FDC_CCR, (uint8_t)(data_rate & 0x03));

    //SEEK + WAIT IRQ + SENSE_INTERRUPT
    if (fdc_send_byte(FDC_CMD_SEEK) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)((head << 2) | drive)) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)cylinder) != FS_OK) goto out;
    if (fdc_wait_irq_async(40000000) != FS_OK) goto out;
    if (fdc_send_byte(FDC_CMD_SENSE_INTERRUPT) != FS_OK) goto out;
    if (fdc_receive_byte(&seek_st0) != FS_OK) goto out;
    if (fdc_receive_byte(&seek_cyl) != FS_OK) goto out;
    if ((seek_st0 & 0xC0) != 0) goto out;

    //SPECIFY — SRT/HUT/HLT, те же значения, что в отлаженном fat12-пути
    if (fdc_send_byte(FDC_CMD_SPECIFY) != FS_OK) goto out;
    if (fdc_send_byte(0xDF) != FS_OK) goto out;
    if (fdc_send_byte(0x02) != FS_OK) goto out;

    //MOTOR ON + небольшая стабилизация
    fdc_motor_on(drive);
    io_wait();
    io_wait();
    io_wait();
    for (volatile int d = 0; d < 200000; d++) asm volatile("nop");

    //DMA setup: дискета -> память
    if (dma_floppy_setup(FLOPPY_DMA_BUFFER, 512, false) != FS_OK) goto out;

    if (api_ptr->floppy_irq_fired_ptr)
        *(volatile uint8_t *)api_ptr->floppy_irq_fired_ptr = 0;

    //READ DATA (MFM)
    if (fdc_send_byte(FDC_CMD_READ_DATA) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)((head << 2) | drive)) != FS_OK) goto out;
    c = (uint8_t)cylinder;
    h = (uint8_t)head;
    r = (uint8_t)sector;
    n = 2;  //512 байт
    if (fdc_send_byte(c) != FS_OK) goto out;
    if (fdc_send_byte(h) != FS_OK) goto out;
    if (fdc_send_byte(r) != FS_OK) goto out;
    if (fdc_send_byte(n) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)eot) != FS_OK) goto out;
    if (fdc_send_byte(0x1B) != FS_OK) goto out;   //GAP3
    if (fdc_send_byte(0xFF) != FS_OK) goto out;   //DTL

    //ЖДЁМ IRQ6
    if (fdc_wait_irq_async(40000000) != FS_OK) goto out;

    //Читаем 7 байт статуса
    if (fdc_receive_byte(&st0) != FS_OK) goto out;
    if (fdc_receive_byte(&st1) != FS_OK) goto out;
    if (fdc_receive_byte(&st2) != FS_OK) goto out;
    if (fdc_receive_byte(&c) != FS_OK) goto out;
    if (fdc_receive_byte(&h) != FS_OK) goto out;
    if (fdc_receive_byte(&r) != FS_OK) goto out;
    if (fdc_receive_byte(&n) != FS_OK) goto out;

    if (st0 & 0xC0) goto out;
    if (st1 != 0 || st2 != 0 || n != 2) goto out;

    memcpy(buffer, (void *)FLOPPY_DMA_BUFFER, 512);
    result = FS_OK;

out:
    fdc_unlock_sched();
    return result;
}

//Запись одного сектора 512 байт из buffer через DMA
int fdc_write_sector_chs(uint8_t drive, uint32_t data_rate, uint32_t eot,
                         uint32_t cylinder, uint32_t head, uint32_t sector,
                         const void *buffer)
{
    uint8_t st0, st1, st2, c, h, r, n;
    uint8_t seek_st0, seek_cyl;

    if (!buffer) return FS_IO_ERROR;

    int result = FS_IO_ERROR;

    fdc_lock_sched();

    outb(FDC_CCR, (uint8_t)(data_rate & 0x03));

    //Позиционирование головки (SEEK)
    if (fdc_send_byte(FDC_CMD_SEEK) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)((head << 2) | drive)) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)cylinder) != FS_OK) goto out;
    if (fdc_wait_irq_async(40000000) != FS_OK) goto out;
    if (fdc_send_byte(FDC_CMD_SENSE_INTERRUPT) != FS_OK) goto out;
    if (fdc_receive_byte(&seek_st0) != FS_OK) goto out;
    if (fdc_receive_byte(&seek_cyl) != FS_OK) goto out;
    if ((seek_st0 & 0xC0) != 0) goto out;

    //SPECIFY
    if (fdc_send_byte(FDC_CMD_SPECIFY) != FS_OK) goto out;
    if (fdc_send_byte(0xDF) != FS_OK) goto out;
    if (fdc_send_byte(0x02) != FS_OK) goto out;

    for (volatile int delay = 0; delay < 200000; delay++) asm volatile("nop");

    //Подготовка данных в DMA-буфере
    memcpy((void *)FLOPPY_DMA_BUFFER, buffer, 512);

    //Настройка DMA на запись
    if (dma_floppy_setup(FLOPPY_DMA_BUFFER, 512, true) != FS_OK) goto out;

    //Врубаем мотор
    fdc_motor_on(drive);
    io_wait();
    io_wait();
    io_wait();

    //Команда WRITE DATA (MFM)
    if (fdc_send_byte(FDC_CMD_WRITE_DATA) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)((head << 2) | drive)) != FS_OK) goto out;
    c = (uint8_t)cylinder;
    h = (uint8_t)head;
    r = (uint8_t)sector;
    n = 2;  //512 байт
    if (fdc_send_byte(c) != FS_OK) goto out;
    if (fdc_send_byte(h) != FS_OK) goto out;
    if (fdc_send_byte(r) != FS_OK) goto out;
    if (fdc_send_byte(n) != FS_OK) goto out;
    if (fdc_send_byte((uint8_t)eot) != FS_OK) goto out;
    if (fdc_send_byte(0x1B) != FS_OK) goto out;   //GPL
    if (fdc_send_byte(0xFF) != FS_OK) goto out;   //DTL

    if (fdc_wait_irq_async(40000000) != FS_OK) goto out;

    //Читаем 7 байт статуса
    if (fdc_receive_byte(&st0) != FS_OK) goto out;
    io_wait();
    if (fdc_receive_byte(&st1) != FS_OK) goto out;
    io_wait();
    if (fdc_receive_byte(&st2) != FS_OK) goto out;
    io_wait();
    if (fdc_receive_byte(&c) != FS_OK) goto out;
    io_wait();
    if (fdc_receive_byte(&h) != FS_OK) goto out;
    io_wait();
    if (fdc_receive_byte(&r) != FS_OK) goto out;
    io_wait();
    if (fdc_receive_byte(&n) != FS_OK) goto out;
    io_wait();

    if (st0 & 0xC0) goto out;   //крах или защита от записи
    if (st1 != 0 || st2 != 0 || n != 2) goto out;

    result = FS_OK;

out:
    fdc_unlock_sched();
    return result;
}
