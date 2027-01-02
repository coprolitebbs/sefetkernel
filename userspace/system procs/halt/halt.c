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
    (void)argc;
    (void)argv;

    printf("Инициализация последовательности отключения операционной системы...\n");

    //Вызываем системный вызов закрытия ОС
    int res = u_halt_os();

    //halt уперся в открытые файлы.
    //Ядро уже уведомило оконного менеджера
    //(событие останова в его очередь клавиатуры) - WM закрывает свои файлы
    //(например, лог debug_log).
    //Даем WM секунду и пробуем еще раз
    if (res == -1)   // HALT_ERR_OPEN_FILES
    {
        printf("Закрытие оконным менеджером служебных файлов...\n");
        uint32_t t0 = get_ticks();
        while (get_ticks() - t0 < 100)
        {
            yield();
        }
        res = u_halt_os();
    }

    //Если управление вернулось сюда - значит выключение сорвалось
    //Анализируем возвращенный ядром код ошибки
    if (res == -1)   // HALT_ERR_OPEN_FILES
    {
        printf("Ошибка: Файловая система имеет открытые файлы!\n");
        printf("Закройте их и попробуйте еще раз.\n");
    }
    else if (res == -2)   // HALT_ERR_VFS_DENIED
    {
        printf("Ошибка: Драйвер низкоуровневой файловой системы блокирует последовательность размонтирования носителя.\n");
    }
    else
    {
        printf("Ошибка: Неизвестная аппаратная или программная ошибка (Код %d).\n", res);
    }

    //Легальный return 0 вернет фокус командной строке Сехмет
    return 0;
}
