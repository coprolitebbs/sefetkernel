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

//udrv.c — пользовательские обертки над драйверным ioctl-интерфейсом
//(SYS_DRV_OPEN / SYS_DRV_IOCTL / SYS_DRV_CLOSE, менеджер drv_user.c).

#include "../include/udrv.h"

int drv_open(const char *name)
{
    int ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret)
                         : "a"(SYS_DRV_OPEN), "b"(name)
                         : "memory");
    return ret;
}

int drv_ioctl(int handle, uint32_t op, void *arg, uint32_t size)
{
    int ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret)
                         : "a"(SYS_DRV_IOCTL), "b"(handle),
                           "c"(op), "d"(arg), "S"(size)
                         : "memory");
    return ret;
}

int drv_close(int handle)
{
    int ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret)
                         : "a"(SYS_DRV_CLOSE), "b"(handle)
                         : "memory");
    return ret;
}
