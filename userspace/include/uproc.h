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

//uproc.h — библиотека процессов (Ring 3): обертки SYS_PROC.
//ABI (оп-коды PROC_OP_*, структуры wm_proc_info_t/proc_list_arg_t) — в wm_ioctl_op.h.
//Политика ядра: su видит и убивает всех, юзер — только свои, UID_NOBODY — никого.

#ifndef UPROC_H
#define UPROC_H

#include <stdint.h>
#include "syscall.h"
#include "wm_ioctl_op.h"

//Список видимых процессов. written = сколько записано.
//0 = успех
int uproc_list(wm_proc_info_t *buf, uint32_t max_entries, uint32_t *written);

//Информация о процессе. 0 = успех, WM_ERR_PERM = чужой/несуществующий
int uproc_info(uint32_t pid, wm_proc_info_t *out);

//Убить процесс (kill самого себя = обычный выход). 0 = успех
int uproc_kill(uint32_t pid);

//Убить процесс и всех его потомков по ppid (ядро пропускает ядерные задачи).
//0 = успех
int uproc_killtree(uint32_t pid);

//Неблокирующий опрос SYS_WAIT_PID: PROCESS_IS_ACTIVE (-2) = жив,
//0 = завершился, -1 = не найден. (u_wait_deity блокирует - WM не годится)
int uproc_wait_poll(uint32_t pid);

#endif
