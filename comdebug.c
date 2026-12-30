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

#include "include-kernel/lib.h"
#include "include-kernel/comdebug.h"
#include "include-kernel/ports_io.h"

#define COM1_PORT 0x3F8

int com_initialized = 0;

void com_init(void)
{
    //Отключаем прерывания
    outb(COM1_PORT + 1, 0x00);
    //Включаем DLAB (доступ к делителю)
    outb(COM1_PORT + 3, 0x80);
    //Устанавливаем делитель на 9600 бод (0x03)
    outb(COM1_PORT + 0, 0x03);
    outb(COM1_PORT + 1, 0x00);
    //8 бит, 1 стоп, без четности, выключаем DLAB
    outb(COM1_PORT + 3, 0x03);
    //Включаем FIFO
    outb(COM1_PORT + 2, 0xC7);
    //Включаем прерывания (опционально, сейчас polling)
    //outb(COM1_PORT + 1, 0x01);
    com_initialized = 1;
}

static void com_wait_ready()
{
    while ((inb(COM1_PORT + 5) & 0x20) == 0);
}

void com_putc(char c)
{
    if (!com_initialized) com_init();
    com_wait_ready();
    outb(COM1_PORT, c);
    //Если нужен перевод строки, отправляем CR
    if (c == '\n')
    {
        com_wait_ready();
        outb(COM1_PORT, '\r');
    }
}

void com_puts(const char *s)
{
    while (*s) com_putc(*s++);
}

void com_puthex(uint32_t val)
{
    const char hex[] = "0123456789ABCDEF";
    com_puts("0x");
    for (int i = 28; i >= 0; i -= 4)
    {
        com_putc(hex[(val >> i) & 0xF]);
    }
}

void com_putdec(uint32_t val)
{
    char buf[11];
    int i = 10;
    buf[10] = '\0';
    if (val == 0) { com_putc('0'); return; }
    while (val && i > 0)
    {
        buf[--i] = '0' + (char)(val % 10);
        val /= 10;
    }
    com_puts(&buf[i]);
}

//Одна строка трассировки жизненного цикла задачи:
//"[TASK] EXIT pid=6 name=snake". name может быть NULL
void com_task_event(const char *event, uint32_t pid, const char *name)
{
    com_puts("[TASK] ");
    com_puts(event);
    com_puts(" pid=");
    com_putdec(pid);
    if (name && name[0])
    {
        com_puts(" name=");
        for (int i = 0; i < 15 && name[i]; i++) com_putc(name[i]);
    }
    com_puts("\n");
}

void com_putstr_hex(const char *label, uint32_t val)
{
    com_puts(label);
    com_puts(": ");
    com_puthex(val);
    com_puts("\n");
}
