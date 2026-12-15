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

#ifndef UDRV_H
#define UDRV_H

//udrv.h — пользовательские обертки над драйверным ioctl-интерфейсом
//(SYS_DRV_OPEN / SYS_DRV_IOCTL / SYS_DRV_CLOSE).

#include <stdint.h>
#include <stddef.h>
#include "syscall.h"
#include "../../drivers/include_drivers/drv_format.h"

//Открыть драйвер по имени из реестра менеджера ("ac97", "usb", ...)
//-> хэндл (>= 0) или DRV_ERR_*
int drv_open(const char *name);

//ioctl: оп — общий (DRV_IOCTL_GET_INFO / DRV_IOCTL_GET_SHARED) или
//приватный оп-код драйвера (например AC97_OP_*).
//Возврат — код драйвера.
int drv_ioctl(int handle, uint32_t op, void *arg, uint32_t size);

int drv_close(int handle);

#endif /* UDRV_H */
