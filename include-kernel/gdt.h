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

#ifndef GDT_H
#define GDT_H

#include <stdint.h>

//Размер GDT: 6 базовых дескрипторов (0..5) + дальние индексы 128/129 под
//16-битные сегменты тримплина PM->RM (см. gdt.c / vbe_rm_blob.asm).
//Пустые записи между 5 и 128 - нули, селекторы на них никогда не грузятся.
#define GDT_ENTRIES       130
#define GDT_IDX_RM_CODE16 128
#define GDT_IDX_RM_DATA16 129

//Селекторы (индекс<<3)
#define GDT_SEL_KERNEL_CODE 0x08
#define GDT_SEL_KERNEL_DATA 0x10
#define GDT_SEL_RM_CODE16   0x0400
#define GDT_SEL_RM_DATA16   0x0408

void tss_init(void);
void update_tss_esp0(uint32_t esp0);
void gdt_init(void);

struct gdt_entry
{
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_middle;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} __attribute__((packed));

struct gdt_ptr
{
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

struct tss_entry
{
    uint32_t link;
    uint32_t esp0;
    uint32_t ss0;
    uint32_t esp1;
    uint32_t ss1;
    uint32_t esp2;
    uint32_t ss2;
    uint32_t cr3;
    uint32_t eip;
    uint32_t eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs;
    uint32_t ldt;
    uint16_t trap;
    uint16_t iomap_base;
} __attribute__((packed));

//Объявления (extern)
extern struct gdt_entry gdt[GDT_ENTRIES];
extern struct gdt_ptr gp;
extern struct tss_entry tss;

#endif
