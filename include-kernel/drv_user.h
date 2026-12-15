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

#ifndef DRV_USER_H
#define DRV_USER_H

//drv_user.c — менеджер драйверов для Ring 3 (ioctl-подобная система).
//
//Реестр именованных драйверов + единые системные вызовы
//SYS_DRV_OPEN / SYS_DRV_IOCTL / SYS_DRV_CLOSE (номера в userspace/include/syscall.h) +
//таймерный опрос timer_poll() из IRQ0.
//ABI описан в drivers/include_drivers/drv_format.h (drv_user_api_t).

#include <stdint.h>
#include <stddef.h>
#include "../drivers/include_drivers/drv_format.h"

struct regs;

//Инициализация (сброс реестра; вызывается из drivers_init())
void drv_user_init(void);

//Зарегистрировать драйвер в реестре Ring 3.
//name — имя для SYS_DRV_OPEN.
//user_api может быть NULL: драйвер виден (DRV_IOCTL_GET_INFO работает),
//но ioctl возвращает DRV_ERR_NOIF.
//Повторная регистрация того же имени обновляет запись.
//Возврат: Индекс в реестре (>= 0) или DRV_ERR_*.
int drv_user_register(const char *name, uint8_t type,
                      const drv_user_api_t *user_api);

//Снять драйвер с регистрации (выгружающихся драйверов пока нет, API - на будущее;
//Открытые хэндлы при этом продолжают отвечать DRV_ERR_NOIF).
void drv_user_unregister(const char *name);

int drv_user_count(void);

//Таймерный опрос всех драйверов:
//Вызывается из обработчика IRQ0 (isr.c) при kernel_schedule_lock == 0, до schedule().
void drv_timer_poll(void);

//Системные вызовы (регистрируются в syscalls_table_init)
void systemcall_drv_open(struct regs *r);
void systemcall_drv_ioctl(struct regs *r);
void systemcall_drv_close(struct regs *r);

#endif /* DRV_USER_H */
