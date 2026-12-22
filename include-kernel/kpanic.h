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

#ifndef KPANIC_H
#define KPANIC_H


#include "bootinfo.h"
#include "draw.h"
#include "debug.h"

typedef struct
{
    const char *label;
    uint32_t    value;
} panic_field_t;


void draw_kernel_panic(const char *title, const panic_field_t *fields, uint32_t count);

//Графическое окно завершения работы
void draw_shutdown_window(const char *title, const char *const *lines, uint32_t count, const char *footer);

#endif
