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

#include "../../include/ustd.h"
#include "../../../include-kernel/lib.h"

int main(int argc, char *argv[])
{
    if (argc < 2)
    {
        printf("mkdir: Неправильный аргумент\n");
        printf("Использование: mkdir [directory_name1] [directory_name2] ...\n");
        return -1;
    }
    for (int i = 1; i < argc; i++)
    {
        const char *dirname = argv[i];
        int res = mkdir(dirname);
        if (res != 0)
        {
            printf("mkdir: Невозможно создать директорию '%s': доступ запрещен, или уже существует\n", dirname);
            continue;
        }
    }
    return 0;
}

