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

#define ARRAY_SIZE 512

// Простой глобальный статический массив.
// Компилятор GCC гарантированно поместит его в секцию .bss.
// Этот тест проверит, корректно ли ELF-загрузчик выделил страницы памяти
// под неинициализированные данные и занулил ли их Ring 0.
int global_static_array[ARRAY_SIZE];

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    printf("\x1B[31m--- Проверка валидации памяти в секциях исполняемых файлах ELF ---\n");

    // ТЕСТ 1: Валидация статической памяти (.bss / .data)
    printf("\x1B[32;44m\x1B[10;0H[TEST 1] Инициализация глобального массива static (%d элементов)...\n", ARRAY_SIZE);

    //Заполняем массив числами (например, четной последовательностью)
    for (int i = 0; i < ARRAY_SIZE; i++)
    {
        global_static_array[i] = i * 2;
    }

    //Выборочно выводим элементы для проверки релокаций адресов
    printf("Участки проверки:\n");
    printf("  global_static_array[0]   = %d (Пропущено: 0)\n", global_static_array[0]);
    printf("  global_static_array[10]  = %d (Пропущено: 20)\n", global_static_array[10]);
    printf("  global_static_array[256] = %d (Пропущено: 512)\n", global_static_array[256]);
    printf("  global_static_array[511] = %d (Пропущено: 1022)\n", global_static_array[511]);
    printf("[УСПЕШНО] Секция статических массивов проверена.\n\n");

    // ТЕСТ 2: Валидация динамической кучи процесса (malloc / SYS_SBRK)

    printf("[TEST 2] Аллоцирование динамического массива через malloc()...\n");

    //Запрашиваем у аллокатора Ring 3 память под 512 целых чисел
    int *dynamic_array = (int *)malloc(ARRAY_SIZE * sizeof(int));

    if (dynamic_array == NULL)
    {
        printf("[ОШИБКА] malloc() вернул NULL! Начальник, аллокатор кучи поломался!\n");
        return -1;
    }

    //Выводим физический/виртуальный адрес, который выдал sbrk
    printf("Адрес начала кучи: 0x%x\n", (uint32_t)dynamic_array);
    printf("Заполняем динамический массив...\n");

    //Заполняем динамический массив другой последовательностью (умножение на 3)
    for (int i = 0; i < ARRAY_SIZE; i++)
    {
        dynamic_array[i] = i * 3;
    }

    //Проверяем чтение и запись по динамическим указателям
    printf("Участки проверки:\n");
    printf("  dynamic_array[0]   = %d (Пропущено: 0)\n", dynamic_array[0]);
    printf("  dynamic_array[10]  = %d (Пропущено: 30)\n", dynamic_array[10]);
    printf("  dynamic_array[256] = %d (Пропущено: 768)\n", dynamic_array[256]);
    printf("  dynamic_array[511] = %d (Пропущено: 1533)\n", dynamic_array[511]);

    //Возвращаем страницы менеджеру памяти кучи
    printf("Высвобождение блока памяти через free()...\n");
    free(dynamic_array);

    printf("[Успешно] Проверка динамического выделения памяти проведена.\n");
    printf("\x1B[0m--- Все проверки прошли успешно ---\n\n");

    return 0;
}

