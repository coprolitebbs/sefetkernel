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

#include "include-kernel/config.h"
#include "include-kernel/lib.h"
#include "include-kernel/vfs.h"
#include "include-kernel/kernel_heap.h"
#include "include-kernel/draw.h"
#include "include-kernel/debug.h"
#include "include-kernel/kload_screen.h"

static void cfg_reset_file(cfg_file_t *cfg_file)
{
    if (cfg_file->buffer_used)
    {
        cfg_file->buffer_pos = 0;
    }
    else
    {
        vfs_seek(cfg_file->fd, 0);
    }
}

//Побуферное или посимвольное чтение строки
static int cfg_get_line(cfg_file_t *cfg_file, char *buf, int max_len)
{
    int idx = 0;
    bool has_physical_data = false;

    if (cfg_file->buffer_used && cfg_file->file_buffer_ptr != NULL)
    {
        //Чтение на полной скорости процессора из кучи ядра Ring 0
        uint8_t *raw_buf = (uint8_t *)cfg_file->file_buffer_ptr;
        while (idx < (max_len - 1) && cfg_file->buffer_pos < cfg_file->file_size)
        {
            char c = (char)raw_buf[cfg_file->buffer_pos++];
            has_physical_data = true;
            if (c == '\r') continue;
            if (c == '\n') break;
            buf[idx++] = c;
        }
    }
    else
    {
        //Резервный посимвольный режим через прямое обращение к VFS
        char c;
        while (idx < (max_len - 1))
        {
            int r = vfs_read(cfg_file->fd, &c, 1);
            if (r <= 0) break;
            has_physical_data = true;
            if (c == '\r') continue;
            if (c == '\n') break;
            buf[idx++] = c;
        }
    }
    buf[idx] = '\0';
    return has_physical_data ? 1 : 0;
}


//Выделение памяти 64КБ под конфиг в куче ядра и кэширование
cfg_file_t *cfg_open(const char *path, uint32_t flags, bool use_bufferisation)
{
    int fd = vfs_open(path, flags);
    if (fd < 0) return NULL;
    //Выделяем память под управляющую структуру

    cfg_file_t *cfg = (cfg_file_t *)kmalloc(sizeof(cfg_file_t));
    if (!cfg)
    {
        vfs_close(fd);
        return NULL;
    }

    cfg->fd = fd;
    cfg->buffer_used = false;
    cfg->file_buffer_ptr = NULL;
    cfg->file_size = 0;
    cfg->buffer_pos = 0;

    if (use_bufferisation)
    {
        fs_stat_t st;
        //Работаем напрямую с vfs_stat
        if (vfs_stat(path, &st) == VFS_STATUS_OK)
        {
            //Ограничение в 64 КБ защищает адресное пространство кучи ядра
            if (st.size > 0 && st.size <= 65536)
            {
                void *buf = kmalloc(st.size);
                if (buf)
                {
                    uint8_t *dst_ptr = (uint8_t *)buf;
                    uint32_t total_bytes_read = 0;
                    bool read_error = false;
                    //Читаем порциями, подстраиваясь под ограничения внутренних буферов VFS
                    while (total_bytes_read < st.size)
                    {
                        uint32_t bytes_to_read = st.size - total_bytes_read;
                        //Задаем безопасный чанк чтения (например, 512 байт под сектор)
                        if (bytes_to_read > 4096)
                        {
                            bytes_to_read = 4096;
                        }
                        //Вызываем vfs_read со смещением в буфере kmalloc
                        int r = vfs_read(fd, dst_ptr + total_bytes_read, bytes_to_read);
                        if (r <= 0)
                        {
                            //Ошибка ввода-вывода или внезапный поврежденный EOF носителя
                            read_error = true;
                            break;
                        }
                        total_bytes_read += r;
                    }
                    if (!read_error && total_bytes_read > 0)
                    {
                        cfg->buffer_used = true;
                        cfg->file_buffer_ptr = buf;
                        cfg->file_size = (size_t)total_bytes_read;
                    }
                    else
                    {
                        kfree(buf);
                    }
                }
            }
        }
    }
    return cfg;
}


//Безопасный сброс дескрипторов и освобождение кучи
void cfg_close(cfg_file_t *cfg_file)
{
    if (!cfg_file) return;
    if (cfg_file->fd >= 0)
    {
        vfs_close(cfg_file->fd);
    }
    if (cfg_file->buffer_used && cfg_file->file_buffer_ptr)
    {
        kfree(cfg_file->file_buffer_ptr);
    }
    kfree(cfg_file);
}


//Функция чтения строки из секции конфига
int cfg_read_string(cfg_file_t *cfg_file, const char *section, const char *key, const char *default_val, char *out_value, int max_len)
{
    if (!cfg_file || !out_value || max_len <= 0) return 0;
    if (!section || !key)
    {
        if (default_val) strncpy(out_value, default_val, max_len - 1);
        else out_value[0] = '\0';
        out_value[max_len - 1] = '\0';
        return 0;
    }

    //Линейный сброс в ОЗУ: Начинаем каждый вызов с чистого листа
    cfg_reset_file(cfg_file);

    bool section_found = false;
    char line_buf[256];
    char clean_line[256];
    char target_sec[128];
    int sec_idx = 0;

    target_sec[sec_idx++] = '{';
    for (int i = 0; section[i] != '\0' && sec_idx < 126; i++)
    {
        target_sec[sec_idx++] = section[i];
    }
    target_sec[sec_idx++] = '}';
    target_sec[sec_idx] = '\0';

    while (cfg_get_line(cfg_file, line_buf, 256) == 1)
    {
        trim(clean_line, line_buf);

        if (clean_line[0] == ';' || clean_line[0] == '#' || clean_line[0] == '\0') continue;

        if (clean_line[0] == '{')
        {
            if (strcmp(clean_line, target_sec) == 0) section_found = true;
            else section_found = false;
            continue;
        }

        if (section_found)
        {
            int eq_idx = -1;
            for (int i = 0; clean_line[i] != '\0'; i++)
            {
                if (clean_line[i] == '=')
                {
                    eq_idx = i;
                    break;
                }
            }
            if (eq_idx > 0)
            {
                clean_line[eq_idx] = '\0';
                char parsed_key[128];
                trim(parsed_key, clean_line);
                if (strcmp(parsed_key, key) == 0)
                {
                    char parsed_val[128];
                    trim(parsed_val, &clean_line[eq_idx + 1]);
                    strncpy(out_value, parsed_val, max_len - 1);
                    out_value[max_len - 1] = '\0';
                    return 1;
                }
            }
        }
    }

    if (default_val) strncpy(out_value, default_val, max_len - 1);
    else out_value[0] = '\0';
    out_value[max_len - 1] = '\0';
    return 0;
}


//Функция чтения int из секции конфига
int cfg_read_int(cfg_file_t *cfg_file, const char *section, const char *key, int default_val)
{
    char val_str[64];
    if (cfg_read_string(cfg_file, section, key, NULL, val_str, 64))
    {
        if (val_str[0] == '\0') return default_val;
        int res = 0, sign = 1, i = 0;
        if (val_str[0] == '-')
        {
            sign = -1;
            i++;
        }
        else if (val_str[0] == '+') i++;
        while (val_str[i] != '\0')
        {
            if (val_str[i] >= '0' && val_str[i] <= '9')
            {
                res = res * 10 + (val_str[i] - '0');
            }
            else break;
            i++;
        }
        return res * sign;
    }
    return default_val;
}


//Функция чтения float из секции конфига
float cfg_read_float(cfg_file_t *cfg_file, const char *section, const char *key, float default_val)
{
    char val_str[64];
    if (cfg_read_string(cfg_file, section, key, NULL, val_str, 64))
    {
        if (val_str[0] == '\0') return default_val;
        float res = 0.0f, sign = 1.0f;
        int i = 0;
        if (val_str[0] == '-')
        {
            sign = -1.0f;
            i++;
        }
        else if (val_str[0] == '+') i++;
        while (val_str[i] != '\0' && val_str[i] != '.')
        {
            if (val_str[i] >= '0' && val_str[i] <= '9') res = res * 10.0f + (float)(val_str[i] - '0');
            else return default_val;
            i++;
        }
        if (val_str[i] == '.')
        {
            i++;
            float div = 10.0f;
            while (val_str[i] != '\0')
            {
                if (val_str[i] >= '0' && val_str[i] <= '9')
                {
                    res += (float)(val_str[i] - '0') / div;
                    div *= 10.0f;
                }
                else break;
                i++;
            }
        }
        return res * sign;
    }
    return default_val;
}


//Функция чтения bool из секции конфига
bool cfg_read_bool(cfg_file_t *cfg_file, const char *section, const char *key, bool default_val)
{
    char val_str[64];
    if (cfg_read_string(cfg_file, section, key, NULL, val_str, 64))
    {
        if (val_str[0] == '\0') return default_val;
        if (strcmp(val_str, "1") == 0 || strcasecmp(val_str, "true") == 0 ||
                strcasecmp(val_str, "yes") == 0 || strcasecmp(val_str, "on") == 0) return true;
        if (strcmp(val_str, "0") == 0 || strcasecmp(val_str, "false") == 0 ||
                strcmp(val_str, "no") == 0 || strcasecmp(val_str, "off") == 0) return false;
    }
    return default_val;
}

//Функция чтения hex-числа формата 0xNN из секции конфига
uint32_t cfg_read_hex(cfg_file_t *cfg_file, const char *section, const char *key, uint32_t default_val)
{
    char val_str[64];
    if (cfg_read_string(cfg_file, section, key, NULL, val_str, 64))
    {
        if (val_str[0] == '\0') return default_val;
        uint32_t res = 0;
        int i = 0;
        if (val_str[0] == '0' && (val_str[1] == 'x' || val_str[1] == 'X')) i = 2;
        if (val_str[i] == '\0') return default_val;
        while (val_str[i] != '\0')
        {
            char c = val_str[i];
            uint32_t digit = 0;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else return default_val;
            res = (res << 4) | digit;
            i++;
        }
        return res;
    }
    return default_val;
}


//Перебор секций конфига по порядку (см. config.h).
//Каждый вызов перечитывает файл с начала и пропускает *index уже выданных
//секций - так курсор не зависит от cfg_read_string/int, перематывающих файл
//(конфиги маленькие, квадратичный перебор не страшен)
int cfg_enum_sections(cfg_file_t *cfg_file, int *index, char *out_name, int max_len)
{
    if (!cfg_file || !index || !out_name || max_len <= 0 || *index < 0) return 0;

    cfg_reset_file(cfg_file);

    int seen = 0;
    char line_buf[256];
    char clean_line[256];

    while (cfg_get_line(cfg_file, line_buf, 256) == 1)
    {
        trim(clean_line, line_buf);

        if (clean_line[0] == ';' || clean_line[0] == '#' || clean_line[0] == '\0') continue;
        if (clean_line[0] != '{') continue;

        int len = 0;
        while (clean_line[len] != '\0') len++;
        if (len < 2 || clean_line[len - 1] != '}') continue;

        //Имя секции - содержимое между скобками
        int name_len = len - 2;
        if (name_len >= max_len) name_len = max_len - 1;

        if (seen == *index)
        {
            for (int i = 0; i < name_len; i++) out_name[i] = clean_line[1 + i];
            out_name[name_len] = '\0';
            (*index)++;
            return 1;
        }
        seen++;
    }

    return 0;
}
