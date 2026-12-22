/*
 * Copyright (C) 2026 SefetOS by Dmitry H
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

//mkuserdir — создание домашней папки текущего пользователя (Ring 3).
//
//Запускается автозапуском boot.cfg ({main} autostart=/bin/mkuserdir.elf):
//К этому моменту login уже отработал, и ядро передало автозапуску креды
//сессии (kernel_task_set_session).
//Поэтому владельцем созданной папки становится сам пользователь:
//ext2 проставляет i_uid/i_gid из кредов создателя (ext2_mkdir).
//
//Права — как в Linux, по возможности:
//  chmod 0770 (rwxrwx---): Владелец и группа superuser могут всё,
//  остальные пользователи не имеют доступа вовсе.
//  chown gid = gid группы superuser из /config/boot/groups.cfg
//  ({group:superuser} gid=): superuser - группа полного доверия,
//  её члены правят друг у друга что угодно даже в домашних папках.
//  Под обычным (не-su) пользователем chown отвергнет ядро - не страшно:
//  Владелец остаётся прежним, а доступ суперпользователям даёт su-флаг.
//
//Отсутствие работы — не ошибка (все случаи — тихий выход 0):
//  - нет имени пользователя (загрузка без входа, например дискетка);
//  - нет /home (дискетка: /config/boot/amount.cfg туда не кладётся, автомонтирования нет;
//    проверяем именно точку монтирования, чтобы не создавать папки в корневой ФС,
//    если automount не сработал);
//  - /home/<имя> уже существует.
//На дискетные образы mkuserdir не ставится вовсе.
//Если программы нет на диске, ядро просто не заспавнит её (task_spawn_from_file вернёт NULL)
//и загрузка продолжится как ни в чём не бывало.

#include "../../include/ustd.h"
#include "../../include/uconfig.h"
#include "../../include/fileattrs.h"
#include "../../include/mount_structures.h"
#include "../../include/syscall.h"    //CHOWN_KEEP (SYS_CHOWN: поле не менять)

#define HOME_ROOT      "/home"
#define HOME_DIR_MODE  0770    //rwxrwx---: владелец + группа superuser, остальным нет
#define GROUPS_CFG     "/config/boot/groups.cfg"

//Убедимся, что /home — это именно точка монтирования (sda5 из amount.cfg),
//а не просто каталог-заглушка в корневой ФС: если automount не отработал,
//домашние папки создавать некуда
static bool home_is_mounted(void)
{
    int n = u_get_mount_count();
    for (int i = 0; i < n; i++)
    {
        u_mount_info_t mi;
        if (u_get_mount_info(i, &mi) != 0) continue;
        if (mi.mount_point[0] == '/' && mi.mount_point[1] == 'h' &&
            mi.mount_point[2] == 'o' && mi.mount_point[3] == 'm' &&
            mi.mount_point[4] == 'e' && mi.mount_point[5] == '\0')
        {
            return true;
        }
    }
    return false;
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    //1) Имя текущего пользователя (SYS_GETUSER: ядро резолвит uid по users.cfg)
    char name[32];
    if (u_getuser(name, sizeof(name)) < 0 || name[0] == '\0')
    {
        return 0;   //загрузка без входа — создавать некому
    }

    //2) /home должен существовать и быть смонтированным томом
    if (!directoryexists(HOME_ROOT) || !home_is_mounted())
    {
        return 0;
    }

    //3) Путь /home/<имя>
    char path[64];
    int n = 0;
    const char *prefix = HOME_ROOT "/";
    while (prefix[n] != '\0') { path[n] = prefix[n]; n++; }
    for (int i = 0; name[i] != '\0' && n < (int)sizeof(path) - 1; i++)
    {
        path[n++] = name[i];
    }
    path[n] = '\0';

    //Уже на месте — молча выходим (повторный запуск безопасен)
    if (directoryexists(path)) return 0;

    if (fileexists(path))
    {
        printf("mkuserdir: Путь %s занят файлом, папка не создана\n", path);
        return 1;
    }

    int r = mkdir(path);
    if (r == -2) return 0;   //уже существует (VFS_STATUS_ALREADY_EXISTS)
    if (r != 0)
    {
        //Как правило - нет права на запись в /home (не-su и /home 0755 root:root):
        //домашнюю папку обычному пользователю должен завести superuser
        printf("mkuserdir: mkdir %s: Ошибка %d (нет прав на /home?)\n", path, r);
        return 1;
    }

    //4) Права: rwxrwx--- и группа superuser
    if (u_chmod(path, HOME_DIR_MODE) != 0)
    {
        printf("mkuserdir: chmod 0770 для %s не удался\n", path);
    }

    cfg_file_t *cfg = cfg_open(GROUPS_CFG, FS_OPEN_READ, true);
    if (cfg)
    {
        int gid_su = cfg_read_int(cfg, "group:superuser", "gid", -1);
        cfg_close(cfg);
        if (gid_su >= 0)
        {
            if (u_chown(path, CHOWN_KEEP, (uint32_t)gid_su) != 0)
            {
                //Не su — ядро откажет; владелец остаётся прежним, это не ошибка
                printf("mkuserdir: Группа superuser не назначена для %s\n", path);
            }
        }
    }

    printf("mkuserdir: Домашняя папка %s готова\n", path);
    return 0;
}
