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

#ifndef CONFIG_H
#define CONFIG_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>


// Ядерная структура управления кэшированным файлом конфигурации
typedef struct
{
    int fd;                  // Глобальный дескриптор VFS ядра
    bool buffer_used;        // Флаг использования буферизации в ОЗУ
    void *file_buffer_ptr;   // Указатель на буфер в куче ядра (kmalloc)
    size_t file_size;        // Реальный размер файла в байтах
    size_t buffer_pos;       // Текущее смещение каретки чтения в памяти
} cfg_file_t;

cfg_file_t *cfg_open(const char *path, uint32_t flags, bool use_bufferisation);
void cfg_close(cfg_file_t *cfg_file);

//Парсер секционированных конфигурационных файлов
int cfg_read_string(cfg_file_t *cfg_file, const char *section, const char *key, const char *default_val, char *out_value, int max_len);
int cfg_read_int(cfg_file_t *cfg_file, const char *section, const char *key, int default_val);
float cfg_read_float(cfg_file_t *cfg_file, const char *section, const char *key, float default_val);
bool cfg_read_bool(cfg_file_t *cfg_file, const char *section, const char *key, bool default_val);
uint32_t cfg_read_hex(cfg_file_t *cfg_file, const char *section, const char *key, uint32_t default_val);

//Перебор секций конфига по порядку: выдаёт по одной секции за вызов (имя без фигурных скобок).
//index - курсор: Сколько секций уже выдано;
//при *index == 0 чтение начинается с начала файла.
//Вернул 0 - секции кончились.
//Чередовать с cfg_read_string/int можно: Они каждый раз читают файл заново
int cfg_enum_sections(cfg_file_t *cfg_file, int *index, char *out_name, int max_len);


#endif
