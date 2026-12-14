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

#include "../../include/ustd.h"
#include "../../../include-kernel/lib.h"

int main(int argc, char *argv[])
{
    if (argc < 2)
    {
        printf("rm: Потерян аргумент\n");
        printf("Использование: rm [file_path1] [file_path2] ...\n");
        return -1;
    }
    for (int i = 1; i < argc; i++)
    {
        const char *filename = argv[i];
        int res = unlink(filename);
        if (res != 0)
        {
            printf("rm: Нельзя удалить '%s': Нет файла или доступ запрещен, код %d\n", filename,res);
            continue;
        }
    }
    return 0;
}

