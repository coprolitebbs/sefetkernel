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

//ACL драйвера: Кто имеет право SYS_DRV_OPEN (см. systemcall_drv_open).
//Проверки в одном месте:
//При открытии,
//Если хэндл открыт, ioctl/close дополнительно требует, чтобы владельцем был вызвавший (drv_open_t.owner_pid).
//  DRV_ACL_USER: любой залогиненный пользователь (uid != UID_NOBODY)
//  DRV_ACL_SU:   только суперпользователь (task->su, член группы superuser).
//                Назначается драйверам прямого доступа к железу/дискам
//                (usb, block, fat12, ext2): их ioctl способен обойти
//                проверки прав VFS и тайминги планировщика.
//Не залогиненные задачи (UID_NOBODY) не имеют доступа ни к одному драйверу.
#define DRV_ACL_USER  0x00
#define DRV_ACL_SU    0x01

//Инициализация (сброс реестра; вызывается из drivers_init())
void drv_user_init(void);

//Зарегистрировать драйвер в реестре Ring 3.
//name — имя для SYS_DRV_OPEN; acl — DRV_ACL_* (кто может открыть).
//user_api может быть NULL: Драйвер виден (DRV_IOCTL_GET_INFO работает), но ioctl возвращает DRV_ERR_NOIF.
//Повторная регистрация того же имени обновляет запись.
//Возврат: Индекс в реестре (>= 0) или DRV_ERR_*.
int drv_user_register(const char *name, uint8_t type, uint8_t acl,
                      const drv_user_api_t *user_api);

//Снять драйвер с регистрации (выгружающихся драйверов пока нет, API - на будущее;
//Открытые хэндлы при этом продолжают отвечать DRV_ERR_NOIF).
void drv_user_unregister(const char *name);

//Закрыть все хэндлы, открытые задачей pid (владелец умер).
//Вызывается из cleanup_tasks() в task.c — без этого слоты протекают,
//а чужие хэндлы умирающих задач остаются "живыми".
void drv_user_task_cleanup(uint32_t pid);

//Проверка пользовательского указателя на доступность Ring 3:
//Диапазон [USER_VA_BASE, USER_STACK_VA_TOP) + реальный маппинг каждой
//затрагиваемой 4К-страницы в адресном пространстве текущей задачи.
//Общая утилита op-протоколов Ring 3 (используется и SYS_WM_IOCTL)
int drv_user_check_ptr(uint32_t ptr, uint32_t size);

int drv_user_count(void);

//Таймерный опрос всех драйверов:
//Вызывается из обработчика IRQ0 (isr.c) при kernel_schedule_lock == 0, до schedule().
void drv_timer_poll(void);

//Системные вызовы (регистрируются в syscalls_table_init)
void systemcall_drv_open(struct regs *r);
void systemcall_drv_ioctl(struct regs *r);
void systemcall_drv_close(struct regs *r);

#endif /* DRV_USER_H */
