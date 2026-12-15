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

int main(int argc, char *argv[])
{
    int count = 0;
    u_printf(510, 400, 0x00FFFFFF, "Тест чтения файла для юзерспейса");

    int res = mkdir("/u_dir");
    u_printf(510, 420, 0x00FFFF00, "u_mkdir статус: %d", res);

    //Создаем и открываем файл на запись внутри новой папки
    int fd_w = open("/u_dir/u_test.txt", FS_OPEN_CREATE | FS_OPEN_WRITE);

    if (fd_w >= 0)
    {
        const char *msg = "OS_ALIVE";
        // Пишем 8 байт текстовых данных напрямую в секторы дискеты через DMA!
        int written = u_write(fd_w, msg, 8);
        u_printf(510, 430, 0x0000FF00, "u_write записал: %d байт", written);
        close(fd_w);
    }
    else
    {
        u_printf(510, 430, 0x00FF0000, "u_write ошибка: Невозможно открыть файл!");
    }

    //Открываем этот же файл на чтение, чтобы проверить физическую запись
    int fd_r = open("/u_dir/u_test.txt", FS_OPEN_READ);
    if (fd_r >= 0)
    {
        char read_buf[16];
        for(int i = 0; i < 16; i++) read_buf[i] = '\0';

        int read_bytes = u_read(fd_r, read_buf, 8);
        if (read_bytes > 0)
        {
            u_printf(510, 440, 0x0000FF00, "u_read успешно, содержимое: %s", read_buf);
        }
        close(fd_r);
    }

    int res_unlink = unlink("/u_dir/u_test.txt");
    u_printf(510, 450, 0x00FFFF00, "u_unlink статус: %d (0 = OK)", res_unlink);

    int res_rmdir = rmdir("/u_dir");
    u_printf(510, 460, 0x00FFFF00, "u_rmdir статус: %d (0 = OK)", res_rmdir);

    // Открываем каталог диска /u_dir/
    int dir_fd = open("/", FS_OPEN_READ);

    if (dir_fd >= 0)
    {
        u_dirent_t entry;
        int current_y = 80;

        u_printf(400, current_y, 0x00FFFF00, "Файлы в папке / :");
        current_y += 15;

        //Крутим цикл, пока системный вызов возвращает 0 (FS_OK)
        while (u_readdir(dir_fd, &entry) == 0)
        {
            u_printf(400, current_y, 0x00FFFFFF, "Ino: %d  Имя: %s", entry.inode, entry.name);
            current_y += 12;
            if (current_y > 500) break;
        }
        close(dir_fd);
        u_printf(400, 70, 0x00FFFF00, "Закрыто");
    }
    else
    {
        u_printf(400, 80, 0x00FF0000, "Ошибка: Корневая директория не открывается!");
    }
    //Просто спим
    //while(1) {
    //u_printf(400, 550, 0x00E0E0E0, "App live, ticks: %d", count++);
    //yield();
    //}
    return 1;
}
