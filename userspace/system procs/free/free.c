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
#include "../../include/umemory.h"

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    am_mem_info_t mem;
    if (get_mem_info(&mem) != 0)
    {
        printf("Функции получения параметров ОЗУ не поддерживаются.\n");
        return -1;
    }

    //Переводим физические страницы (4096 байт) в Килобайты
    uint32_t total_kb = (mem.total_pages * 4096) / 1024;
    uint32_t used_kb  = (mem.used_pages * 4096) / 1024;
    uint32_t free_kb  = (mem.free_pages * 4096) / 1024;

    //Переводим байты кучи ядра в Килобайты
    uint32_t heap_total_kb = mem.heap_total_bytes / 1024;
    uint32_t heap_used_kb  = mem.heap_used_bytes / 1024;
    uint32_t heap_free_kb  = (mem.heap_total_bytes - mem.heap_used_bytes) / 1024;

    printf("\n=== Заполнение памяти SEFETOS ===\n");
    printf("Регион памяти     Всего    Использовано     Свободно\n");
    printf("--------------------------------------------------\n");

    //Выводим физическое ОЗУ (PMM)
    printf("Физическая ОЗУ:    %d Кб    %d Кб    %d Кб  (%d МБ всего)\n",
           total_kb, used_kb, free_kb, total_kb / 1024);

    //Выводим кучу ядра Ring 0 (kmalloc)
    printf("Куча ядра:     %d Кб    %d Кб    %d Кб\n",
           heap_total_kb, heap_used_kb, heap_free_kb);

    //Дополнительный расчет процента загрузки оперативной памяти
    uint32_t pct = (used_kb * 100) / total_kb;
    printf("--------------------------------------------------\n");
    printf("Процент загрузки ОЗУ: %d%%\n\n", pct);

    return 0;
}

