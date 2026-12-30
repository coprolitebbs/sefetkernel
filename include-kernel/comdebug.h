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

#ifndef COMDEBUG_H
#define COMDEBUG_H

#include <stdint.h>

void com_init(void);
void com_putc(char c);
void com_puts(const char *s);
void com_puthex(uint32_t val);
//Десятичный вывод беззнакового 32-битного (pid задач в логе жизненного цикла -
//в тех же числах, что и userspace-логи)
void com_putdec(uint32_t val);
//Строка трассировки жизненного цикла задачи: "[TASK] EXIT pid=6 name=snake"
void com_task_event(const char *event, uint32_t pid, const char *name);
void com_putstr_hex(const char *label, uint32_t val);

#endif
