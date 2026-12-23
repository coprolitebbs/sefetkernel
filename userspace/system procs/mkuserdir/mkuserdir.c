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
//Отсутствие работы (тихий выход 0):
//  - нет имени пользователя (загрузка без входа, например дискетка);
//  - /home/<имя> уже существует.
//Есть /home - используем как есть
//Нет /home вовсе - сообщаем и выходим (код 1).
//На дискетные образы mkuserdir не ставится вовсе.
//Если программы нет на диске, ядро просто не заспавнит её (task_spawn_from_file вернёт NULL)
//и загрузка продолжится дальше

#include "../../include/ustd.h"
#include "../../include/uconfig.h"
#include "../../include/fileattrs.h"
#include "../../include/syscall.h"    //CHOWN_KEEP (SYS_CHOWN: поле не менять)

#define HOME_ROOT      "/home"
#define HOME_DIR_MODE  0770    //rwxrwx---: владелец + группа superuser, остальным нет
#define GROUPS_CFG     "/config/boot/groups.cfg"

//printf в ustd печатает %d как беззнаковый (было "Ошибка 4294967293"),
//поэтому строку кода со знаком собираем сами
static void err_code_str(int code, char *out, int out_size)
{
    int n = 0;
    uint32_t mag;
    if (code < 0)
    {
        out[n++] = '-';
        mag = 0u - (uint32_t)code;   //модуль без 64-битной арифметики
    }
    else
    {
        mag = (uint32_t)code;
    }

    char num[16];
    int i = 0;
    if (mag == 0) num[i++] = '0';
    while (mag > 0)
    {
        num[i++] = (char)('0' + (mag % 10));
        mag /= 10;
    }
    while (i > 0 && n < out_size - 1)
    {
        out[n++] = num[--i];
    }
    out[n] = '\0';
}

//Коды FS_* (fileattrs.h) - то, что доходит от драйвера ФС через VFS
static const char *fs_error_text(int code)
{
    switch (code)
    {
        case -1:  return "путь не найден";
        case -2:  return "уже существует";
        case -3:  return "нет места (диск или каталог полон)";
        case -4:  return "неверный путь";
        case -5:  return "доступ запрещен";
        case -6:  return "ошибка ввода-вывода";
        case -7:  return "ФС повреждена";
        case -8:  return "операция не поддерживается";
        case -9:  return "неверный дескриптор";
        case -11: return "таблица переполнена";
        default:  return "см. коды FS_* в fileattrs.h";
    }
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

    //2) /home должна существовать - используем как есть, смонтирована или нет.
    //Нет вовсе (кривой образ) - сообщаем и выходим
    if (!directoryexists(HOME_ROOT))
    {
        printf("mkuserdir: Папка %s не найдена, домашняя папка не создана\n", HOME_ROOT);
        return 1;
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
        //Как правило это не права: под su-пользователем проверка прав пропускается.
        //Коды FS_* (fileattrs.h): -3 = нет места, -5 = доступ, -6 = ввод-вывод
        char code_str[16];
        err_code_str(r, code_str, sizeof(code_str));
        printf("mkuserdir: mkdir %s: ошибка %s (%s)\n", path, code_str, fs_error_text(r));
        printf("mkuserdir: Домашняя папка %s не создана\n", path);
        return 1;
    }

    //4) Права: rwxrwx--- и группа superuser
    if (u_chmod(path, HOME_DIR_MODE) != 0)
    {
        printf("mkuserdir: Установка атрибутов 0770 для %s не удалась\n", path);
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
