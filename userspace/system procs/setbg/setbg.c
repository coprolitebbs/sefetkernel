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
#include "../../include/umemory.h"
#include "../../include/uimage.h"
#include "../../../include-kernel/lib.h"

int main(int argc, char *argv[])
{
    if (argc < 2)
    {
        printf("setbg: Не найден файловый аргумент\n");
        printf("Использование: setbg [-t (tile mode)] [-s (stretch mode)] [file.tga]\n");
        return -1;
    }
    // По умолчанию 0 (Center)
    uint32_t mode = 0;
    const char *filepath = NULL;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-t") == 0)
        {
            mode = 1; // TILE
        }
        else if (strcmp(argv[i], "-s") == 0)
        {
            mode = 2; // STRETCH
        }
        else
        {
            filepath = argv[i];
        }
    }

    if (!filepath)
    {
        printf("setbg: Не указано конечное изображение TGA\n");
        return -1;
    }

    //Запрашиваем параметры графического режима у ядра
    uint32_t scr_pitch = 0, scr_bpp = 0, scr_width = 0, scr_height = 0;
    get_fb_info(&scr_pitch, &scr_bpp, &scr_width, &scr_height);

    //Страховочный фолбек
    if (scr_width == 0 || scr_height == 0 || scr_bpp == 0)
    {
        scr_width = 1024;
        scr_height = 768;
        scr_bpp = 32;
        scr_pitch = 1024 * 4;
    }

    if (mode == 2)
    {
        printf("Mode: Растягивание до размеров экрана.\n");
    }
    else if (mode == 1)
    {
        printf("Mode: Заполнени е шаблоном.\n");
    }
    else
    {
        printf("Mode: Центрирование 1:1.\n");
    }

    printf("Декодирование обоев: %s...\n", filepath);

    //Загружаем TGA с передачей выбранного численного режима упаковки
    uint8_t *wp_buffer = load_tga_to_buffer(filepath, scr_width, scr_height, scr_bpp, scr_pitch, mode,nullptr);
    if (!wp_buffer)
    {
        printf("setbg: Ошибка декодирования или не найден TGA-файл: %s\n", filepath);
        return -1;
    }

    //Вычисляем итоговый размер буфера в байтах на базе ядерного pitch
    uint32_t wp_size_bytes = scr_height * scr_pitch;

    printf("Загрузка пикселей в регистры видеопамяти Ring 0...\n");

    int res = set_wallpaper(wp_buffer, wp_size_bytes);

    //Сразу же очищаем Userspace-память процесса
    free(wp_buffer);

    if (res != 0)
    {
        printf("setbg: Отказ драйвера\n");
        return -1;
    }

    //Принудительно вызываем системную очистку экрана
    clear_screen();

    return 0;
}

