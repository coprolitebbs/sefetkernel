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

//uproc.c — библиотека процессов (Ring 3): обертки SYS_PROC.

#include "../include/uproc.h"

//eax = SYS_PROC, ebx = op, ecx = uarg, edx = uarg_size -> eax = WM_OK / WM_ERR_*
static int uproc_call(uint32_t op, const void *uarg, uint32_t size)
{
    int ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(SYS_PROC), "b"(op), "c"(uarg), "d"(size)
                         : "memory");
    return ret;
}

int uproc_list(wm_proc_info_t *buf, uint32_t max_entries, uint32_t *written)
{
    proc_list_arg_t arg;
    arg.max_entries = max_entries;
    arg.entries     = buf;
    int ret = uproc_call(PROC_OP_LIST, &arg, sizeof(arg));
    if (ret == WM_OK && written) *written = arg.written;
    return ret;
}

int uproc_info(uint32_t pid, wm_proc_info_t *out)
{
    if (!out) return WM_ERR_BADARG;
    out->pid = pid;
    return uproc_call(PROC_OP_INFO, out, sizeof(*out));
}

int uproc_kill(uint32_t pid)
{
    proc_pid_arg_t arg;
    arg.pid = pid;
    return uproc_call(PROC_OP_KILL, &arg, sizeof(arg));
}

int uproc_killtree(uint32_t pid)
{
    proc_pid_arg_t arg;
    arg.pid = pid;
    return uproc_call(PROC_OP_KILLTREE, &arg, sizeof(arg));
}

int uproc_wait_poll(uint32_t pid)
{
    int ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(SYS_WAIT_PID), "b"(pid) : "memory", "cc");
    return ret;
}
