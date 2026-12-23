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

#include "include/ext2_driver.h"
#include "include/ext2_internal.h"
#include "include/ext2_disk.h"
#include "../../include-kernel/bootinfo.h"
#include "../../include-kernel/lib.h"
#include "../../include-kernel/ports_io.h"

ext2_volume_t ext2_volumes[EXT2_MAX_VOLUMES];
ext2_volume_t *ext2_volumes_ptr;
static ext2_volume_t *ext2_vols[EXT2_MAX_VOLUMES];

ext2_file_t ext2_files[EXT2_MAX_OPEN_FILES];
ext2_file_t *ext2_files_ptr;

uint8_t bg_desc_tables[EXT2_MAX_VOLUMES * 512] __attribute__((aligned(4)));
uint8_t *bg_desc_tables_ptr;

uint8_t ext2_path_buffer[EXT2_PATH_MAX] __attribute__((aligned(4)));
uint8_t *ext2_path_buffer_ptr;

fs_driver_api_t api;
fs_driver_api_t *api_ptr;

description_driver_api_t descr_api;

//  ----- внутренние функции  -----



//  -----  внешние функции  -----

int ext2_mount(uint32_t drive)
{
    if (drive >= EXT2_MAX_VOLUMES) return FS_INVALID_HANDLE;
    for (int i = 0; i < EXT2_MAX_VOLUMES; i++)
    {
        if (ext2_vols[i] && ext2_vols[i]->drive == drive && ext2_vols[i]->mounted) return FS_OK;
    }
    int fnd = -1;
    for(int i = 0; i < EXT2_MAX_VOLUMES; ++i)
    {
        //ext2_volume_t *vol = &ext2_volumes_ptr[i];
        //if(vol->mounted == 0) {
        //        fnd = i;
        //        break;
        //}
        if (ext2_vols[i] == 0)
        {
            fnd = i;
            break;
        }
    }
    if(fnd == -1) return FS_TOO_MANY;

    //ext2_volume_t *vol = &ext2_volumes_ptr[fnd];
    ext2_volume_t *vol = (ext2_volume_t*)api_ptr->malloc_ptr(sizeof(ext2_volume_t));
    if (!vol) return FS_IO_ERROR;
    memset(vol, 0, sizeof(ext2_volume_t));
    vol->drive = drive;

    //uint8_t sb_buf[1024]; // Буфер на 1024 байта (2 сектора)
    uint8_t *sb_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
    if (!sb_buf) return FS_IO_ERROR;
    bool found_fs = false;
    uint32_t detected_start_lba = 0;
    //int r = FS_CORRUPTED;

    for (uint32_t scan_lba = 0; scan_lba <= 64; scan_lba++)
    {
        //Суперблок EXT2 всегда смещен ровно на 1024 байта (2 сектора) от начала ФС
        uint32_t target_lba = scan_lba + 2;

        //Читаем 2 сектора суперблока независимой функцией ATA диска
        int r;
        uint8_t ksl_we0 = KSL_ACQUIRE(api_ptr->schedule_lock_ptr);
        if (api_ptr->block_device_driver_enabled && api_ptr->block)
        {
            r = api_ptr->block->read(vol->drive, (uint64_t)target_lba, 2, sb_buf);
        }
        else
        {
            r = ext2_disk_read_sectors(target_lba, 2, sb_buf);
        }
        KSL_RELEASE(api_ptr->schedule_lock_ptr, ksl_we0);
        if (r != FS_OK) continue;

        ext2_superblock_t *test_sb = (ext2_superblock_t *)sb_buf;

        // Проверяем магическое число EXT2 (0xEF53)
        if (test_sb->s_magic == EXT2_MAGIC &&
                test_sb->s_log_block_size <= 4 &&
                test_sb->s_blocks_count > 0 &&
                test_sb->s_blocks_count < 0x40000000 &&
                test_sb->s_inodes_count > 0 &&
                test_sb->s_blocks_per_group > 0 &&
                test_sb->s_blocks_per_group <= 32768 &&
                test_sb->s_inodes_per_group > 0 &&
                test_sb->s_inodes_per_group <= 32768 &&
                test_sb->s_first_data_block <= 1 &&
                test_sb->s_block_group_nr == 0)
        {

            found_fs = true;
            detected_start_lba = scan_lba;
            memcpy(&vol->sb, sb_buf, sizeof(ext2_superblock_t));
            //api_ptr->__ext2_dbg_hit_lba = scan_lba;
            break;
        }

        if (scan_lba == 64)
        {
            uint32_t magic_obs = sb_buf[56] | ((uint32_t)sb_buf[57] << 8);
            api_ptr->__ext2_dbg_hit_lba =
                0xAA000000u
                | ((uint32_t)(r & 0xFF) << 16)        //код возврата block->read
                | (magic_obs & 0xFFFF);               //что увидели на месте magic
        }

    }

    api_ptr->free_ptr(sb_buf);

    if (!found_fs)
    {

        return FS_CORRUPTED; //Файловая система EXT2 не найдена на диске
    }

    //Фиксируем динамически вычисленный старт раздела
    vol->partition_start_lba = detected_start_lba;

    //Вычисляем размер логического блока ФС
    vol->block_size = 1024 << vol->sb.s_log_block_size;
    vol->sectors_per_block = vol->block_size / 512;

    //Извлекаем размер структуры инода
    if (vol->sb.s_rev_level == 0)
    {
        vol->inode_size = 128;
    }
    else
    {
        vol->inode_size = vol->sb.s_inode_size;
    }
    //Вычисляем общее количество групп блоков
    vol->groups_count = (vol->sb.s_blocks_count + vol->sb.s_blocks_per_group - 1) / vol->sb.s_blocks_per_group;
    //Считываем таблицу дескрипторов групп блоков (BGDT).
    //При размере блока 1024 байта суперблок занимает Блок 1,
    //а таблица дескрипторов групп начинается ровно с Блока 2 ФС.
    uint32_t bgdt_block = (vol->block_size == 1024) ? 2 : 1;
    uint32_t bgdt_lba = vol->partition_start_lba + (bgdt_block * vol->sectors_per_block);

    uint32_t bgdt_size_bytes = vol->groups_count * sizeof(ext2_bg_desc_t);
    uint32_t bgdt_sectors = (bgdt_size_bytes + 512 - 1) / 512;

    vol->bg_desc_table = (uint8_t*)api_ptr->malloc_ptr(4096);//bg_desc_tables_ptr + (drive * 512);

    if (bgdt_size_bytes > /*sizeof(vol->bg_desc_table)*/512)
    {
        //api_ptr->free_ptr(sb_buf);
        return FS_NOT_SUPPORTED;
    }

    //Читаем дескрипторы групп блоков с жесткого диска
    //int r = ext2_disk_read_sectors(bgdt_lba, bgdt_sectors, vol->bg_desc_table);
    int r = ext2_disk_read_sectors_via(vol, bgdt_lba, bgdt_sectors, vol->bg_desc_table);

    if (r != FS_OK)
    {
        //api_ptr->free_ptr(sb_buf);
        return FS_IO_ERROR;
    }

    ext2_bg_desc_t *check_bg = (ext2_bg_desc_t *)vol->bg_desc_table;
    if (check_bg->bg_inode_bitmap == 0)
    {
        //Контроллер диска вернул нули вместо реальных данных таблицы дескрипторов ФС
        return FS_CORRUPTED;
    }

    ext2_vols[fnd] = vol;
    vol->mounted = true;
    return FS_OK; //EXT2 успешно примонтирован и полностью изолирован
}


int ext2_unmount(void *volume)
{
    if (!volume) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)volume;
    if (!vol->mounted) return FS_IO_ERROR;
    //Проверяем открытые файлы/каталоги этого тома
    for (int fd = 0; fd < EXT2_MAX_OPEN_FILES; fd++)
    {
        ext2_file_t *file = &ext2_files_ptr[fd];
        if (!file->used) continue;
        if (file->vol == vol) return FS_ACCESS_DENIED;
    }
    vol->mounted = 0;
    return FS_OK;
}


void *ext2_get_volume(uint32_t id)
{
    if(id >= EXT2_MAX_VOLUMES) return 0;
    for (int i = 0; i < EXT2_MAX_VOLUMES; i++)
    {
        if (ext2_vols[i] && ext2_vols[i]->drive == id && ext2_vols[i]->mounted) return ext2_vols[i];
    }
    return 0;
}

int ext2_lookup_in_dir(ext2_volume_t *vol, uint32_t dir_inode_no, const char *name, void *out_ptr, uint32_t *out_entry_id)
{
    if (!vol || !name || !out_ptr || !out_entry_id) return FS_IO_ERROR;
    if (!vol->mounted) return FS_IO_ERROR;

    if (name[0] == '/') name++;
    uint32_t name_len = strlen(name);
    if (name_len == 0) return FS_INVALID_PATH;

    ext2_inode_t dir_inode;
    int r = ext2_read_inode(vol, dir_inode_no, &dir_inode);
    if (r != FS_OK) return r;

    if ((dir_inode.i_mode & 0x4000) == 0) return FS_INVALID_PATH;

    uint8_t *dir_buf = (uint8_t *)api_ptr->malloc_ptr(vol->block_size);
    if (!dir_buf) return FS_IO_ERROR;
    //memset(dir_buf, 0xAA, 4096);

    for (int b = 0; b < 12; b++)
    {
        uint32_t block_no = dir_inode.i_block[b];
        if (block_no == 0) break;

        r = ext2_read_block(vol, block_no, dir_buf);
        if (r != FS_OK)
        {
            api_ptr->free_ptr(dir_buf);
            return r;
        }

        uint32_t offset = 0;
        while (offset < vol->block_size)
        {
            ext2_dir_entry_t *entry = (ext2_dir_entry_t *)(dir_buf + offset);
            if (entry->rec_len == 0) break;

            uint32_t real_name_len = entry->name_len & 0xFF;
            if (entry->inode != 0 && real_name_len == name_len)
            {
                int match = 1;
                for (uint32_t j = 0; j < name_len; j++)
                {
                    if (entry->name[j] != name[j])
                    {
                        match = 0;
                        break;
                    }
                }
                if (match)
                {
                    ext2_inode_t file_inode;
                    r = ext2_read_inode(vol, entry->inode, &file_inode);
                    if (r != FS_OK)
                    {
                        api_ptr->free_ptr(dir_buf);
                        return r;
                    }
                    memcpy(out_ptr, &file_inode, sizeof(ext2_inode_t));
                    *out_entry_id = entry->inode;
                    api_ptr->free_ptr(dir_buf);
                    return FS_OK;
                }
            }
            offset += entry->rec_len;
        }
    }

    api_ptr->free_ptr(dir_buf);
    return FS_NOT_FOUND;
}


int ext2_lookup(void *vol_ptr, const char *name, void *out_ptr, uint32_t *out_entry_id)
{
    if (!vol_ptr || !name || !out_ptr || !out_entry_id) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    //Перенаправляем поиск в универсальную функцию, стартуя с корня (EXT2_ROOT_INO)
    return ext2_lookup_in_dir(vol, EXT2_ROOT_INO, name, out_ptr, out_entry_id);
}




//Unix DAC:
//Права пути (fs_perm_t) для VFS.
//Пути — относительно точки монтирования;
//пустой путь или "/" — корень тома.
//Вызывается из vfs_check_* перед открытием/удалением

static int ext2_get_perm(void *vol_ptr, const char *path, fs_perm_t *out);
int ext2_find_parent_inode(ext2_volume_t *vol, const char *path, uint32_t *out_parent_inode_no, char *out_child_name);

//Резолв пути в инод для get_perm/chmod/chown:
//"" или "/" — корень тома, иначе родитель + имя через find_parent + lookup.
//Возврат FS_OK и заполненные out_inode/out_inode_no при успехе
static int ext2_resolve_inode(ext2_volume_t *vol, const char *path,
                              ext2_inode_t *out_inode, uint32_t *out_inode_no)
{
    if (!path || path[0] == '\0' || (path[0] == '/' && path[1] == '\0'))
    {
        //Корень тома
        *out_inode_no = EXT2_ROOT_INO;
        return ext2_read_inode(vol, EXT2_ROOT_INO, out_inode);
    }

    uint32_t parent_inode_no = EXT2_ROOT_INO;
    char child_name[256];

    int r = ext2_find_parent_inode(vol, path, &parent_inode_no, child_name);
    if (r != FS_OK) return r;

    return ext2_lookup_in_dir(vol, parent_inode_no, child_name, out_inode, out_inode_no);
}

//Пустой путь или "/" — корень тома. Вызывается из vfs_check_* перед открытием/удалением
static int ext2_get_perm(void *vol_ptr, const char *path, fs_perm_t *out)
{
    if (!vol_ptr || !out) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    ext2_inode_t inode;
    uint32_t inode_no = 0;

    int r = ext2_resolve_inode(vol, path, &inode, &inode_no);
    if (r != FS_OK) return r;

    out->uid  = inode.i_uid;
    out->gid  = inode.i_gid;
    out->mode = inode.i_mode; //тип файла в старших битах + rwxrwxrwx
    return FS_OK;
}

//SYS_CHMOD: Смена rwx-бит инода.
//Тип файла (старшие биты 0xF000) сохраняется, права записываются на диск
static int ext2_chmod(void *vol_ptr, const char *path, uint32_t mode)
{
    if (!vol_ptr || !path) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    ext2_inode_t inode;
    uint32_t inode_no = 0;

    int r = ext2_resolve_inode(vol, path, &inode, &inode_no);
    if (r != FS_OK) return r;

    inode.i_mode = (uint16_t)((inode.i_mode & 0xF000u) | (mode & 0x0FFFu));
    return ext2_write_inode(vol, inode_no, &inode);
}

//SYS_CHOWN: Смена владельца/группы инода (FS_CHOWN_KEEP — поле не менять)
static int ext2_chown(void *vol_ptr, const char *path, uint32_t uid, uint32_t gid)
{
    if (!vol_ptr || !path) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    //ext2 хранит 16-битные uid/gid
    if ((uid != FS_CHOWN_KEEP && uid > 0xFFFFu) ||
        (gid != FS_CHOWN_KEEP && gid > 0xFFFFu))
    {
        return FS_IO_ERROR;
    }

    ext2_inode_t inode;
    uint32_t inode_no = 0;

    int r = ext2_resolve_inode(vol, path, &inode, &inode_no);
    if (r != FS_OK) return r;

    if (uid != FS_CHOWN_KEEP) inode.i_uid = (uint16_t)uid;
    if (gid != FS_CHOWN_KEEP) inode.i_gid = (uint16_t)gid;
    return ext2_write_inode(vol, inode_no, &inode);
}

int ext2_find_parent_inode(ext2_volume_t *vol, const char *path, uint32_t *out_parent_inode_no, char *out_child_name)
{
    if (!vol || !path || !out_parent_inode_no || !out_child_name) return FS_IO_ERROR;
    uint32_t current_dir_inode = EXT2_ROOT_INO; //Начинаем всегда с корня ФС

    //Безопасно копируем длинный путь в глобальный буфер драйвера (до 4095 байт)
    strncpy((char *)ext2_path_buffer_ptr, path, EXT2_PATH_MAX - 1);
    ext2_path_buffer_ptr[EXT2_PATH_MAX - 1] = '\0'; //Жесткий терминальный нуль

    //Убираем ведущий слэш для корректной токенизации
    char *p = (char *)ext2_path_buffer_ptr;
    if (*p == '/') p++;

    //Если передан чистый корень "/", то токенизировать нечего
    if (*p == '\0')
    {
        return FS_INVALID_PATH;
    }

    char *saveptr = NULL;
    char *token = strtok_r(p, "/",&saveptr);
    char *next_token = strtok_r(NULL, "/", &saveptr);

    if (token == NULL) return FS_INVALID_PATH;

    //Итерируемся по элементам пути, пока не дойдем до последнего имени файла
    while (next_token != NULL)
    {
        ext2_inode_t dir_inode;
        uint32_t found_inode_no = 0;

        //Ищем подпапку 'token' внутри текущего 'current_dir_inode' каталога
        int r = ext2_lookup_in_dir(vol, current_dir_inode, token, &dir_inode, &found_inode_no);
        if (r != FS_OK) return r; // Промежуточный каталог отсутствует

        //Убеждаемся, что найденный дескриптор — действительно каталог
        if ((dir_inode.i_mode & 0x4000) == 0) return FS_INVALID_PATH;

        current_dir_inode = found_inode_no; //Спускаемся на уровень ниже
        token = next_token;
        next_token = strtok_r(NULL, "/", &saveptr);
    }

    //В 'token' теперь лежит чистое имя целевого файла, а в 'current_dir_inode' — инод его папки
    *out_parent_inode_no = current_dir_inode;

    //Имя конкретного файла/папки в EXT2 не может превышать 255 символов,
    //поэтому внешний буфер out_child_name[256] не вылез за границы
    strcpy(out_child_name, token);

    return FS_OK;
}



//Добавление записи каталога в родительский каталог (общий путь touch/mkdir).
//Сканируем все прямые блоки каталога (i_block[0..11]):
//Запись кладется в slack последней записи последнего непустого блока,
//если slack'а нет - каталог растет
//i_size/i_blocks/i_block[i] растущего каталога обновляются здесь;
//i_links_count (+1 подкаталог) инкрементирует вызывающий (mkdir).
//file_type: 1 = регулярный файл, 2 = каталог (EXT2_FT_DIR).
static int ext2_dir_add_entry(ext2_volume_t *vol, uint32_t parent_inode_no,
                              const char *child_name, uint32_t child_inode_no,
                              uint16_t file_type)
{
    if (!vol || !child_name || !child_inode_no) return FS_IO_ERROR;

    uint32_t name_len = strlen(child_name);
    if (name_len == 0 || name_len > 255) return FS_INVALID_PATH;
    uint32_t need = (8 + name_len + 3) & ~3;   //минимальная длина новой записи

    ext2_inode_t parent_inode;
    int r = ext2_read_inode(vol, parent_inode_no, &parent_inode);
    if (r != FS_OK) return r;

    uint32_t block_size = vol->block_size;
    uint8_t *dir_buf = (uint8_t *)api_ptr->malloc_ptr(block_size);
    if (!dir_buf) return FS_IO_ERROR;

    int first_free_slot = -1;   //первый нулевой i_block[i] (конец списка блоков)

    //1) Ищем slack в последней записи последнего непустого блока
    for (int b = 0; b < 12; b++)
    {
        uint32_t blk = parent_inode.i_block[b];
        if (blk == 0)
        {
            first_free_slot = b;
            break;
        }

        r = ext2_read_block(vol, blk, dir_buf);
        if (r != FS_OK)
        {
            api_ptr->free_ptr(dir_buf);
            return r;
        }

        uint32_t offset = 0;
        int last_off = -1;
        while (offset < block_size)
        {
            ext2_dir_entry_t *e = (ext2_dir_entry_t *)(dir_buf + offset);
            if (e->rec_len < 8 || (e->rec_len & 3) || offset + e->rec_len > block_size)
            {
                api_ptr->free_ptr(dir_buf);
                return FS_CORRUPTED;   //битая запись: не лезем дальше
            }
            if (offset + e->rec_len >= block_size)
            {
                last_off = (int)offset;
                break;
            }
            offset += e->rec_len;
        }

        if (last_off < 0)
        {
            api_ptr->free_ptr(dir_buf);
            return FS_CORRUPTED;
        }

        ext2_dir_entry_t *last = (ext2_dir_entry_t *)(dir_buf + last_off);
        uint32_t last_real = (8 + (last->name_len & 0xFF) + 3) & ~3;

        if (last->rec_len < last_real)   //запись ужимать нельзя - карта битая
        {
            api_ptr->free_ptr(dir_buf);
            return FS_CORRUPTED;
        }

        if (last->rec_len - last_real >= need)
        {
            //Сплит: Последнюю запись ужимаем до реальной длины,
            //новую кладем следом с остатком rec_len
            uint32_t old_rec = last->rec_len;
            last->rec_len = (uint16_t)last_real;

            ext2_dir_entry_t *ne = (ext2_dir_entry_t *)(dir_buf + last_off + last_real);
            ne->inode = child_inode_no;
            ne->rec_len = (uint16_t)(old_rec - last_real);
            ne->name_len = (uint16_t)(name_len | (file_type << 8));
            memcpy(ne->name, child_name, name_len);

            r = ext2_write_block(vol, blk, dir_buf);
            api_ptr->free_ptr(dir_buf);
            return r;
        }
        //slack'а нет - Смотрим следующий блок каталога
    }

    //2) Slack'а нет нигде - каталог растет (нужен свободный слот i_block)
    if (first_free_slot < 0)
    {
        //Все 12 прямых блоков заняты и полны:
        //Косвенные блоки каталогов не поддерживаем - честный FS_NO_SPACE вместо порчи каталога
        api_ptr->free_ptr(dir_buf);
        return FS_NO_SPACE;
    }

    uint32_t new_blk = 0;
    r = ext2_alloc_block(vol, 0, &new_blk);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(dir_buf);
        return r;
    }

    memset(dir_buf, 0, block_size);
    ext2_dir_entry_t *ne = (ext2_dir_entry_t *)dir_buf;
    ne->inode = child_inode_no;
    ne->rec_len = (uint16_t)block_size;   //единственная запись на весь блок
    ne->name_len = (uint16_t)(name_len | (file_type << 8));
    memcpy(ne->name, child_name, name_len);

    r = ext2_write_block(vol, new_blk, dir_buf);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(dir_buf);
        return r;
    }

    parent_inode.i_block[first_free_slot] = new_blk;
    parent_inode.i_blocks += vol->sectors_per_block;
    parent_inode.i_size += block_size;

    r = ext2_write_inode(vol, parent_inode_no, &parent_inode);
    api_ptr->free_ptr(dir_buf);
    return r;
}

int ext2_touch(void *vol_ptr, const char *path)
{
    if (!vol_ptr || !path) return FS_INVALID_PATH;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_INVALID_HANDLE;

    uint32_t parent_inode_no = EXT2_ROOT_INO;
    char child_name[256];

    const char *slash_check = path;
    if (*slash_check == '/') slash_check++;

    bool has_subdirectories = false;
    while (*slash_check != '\0')
    {
        if (*slash_check == '/')
        {
            has_subdirectories = true;
            break;
        }
        slash_check++;
    }

    int r = ext2_find_parent_inode(vol, path, &parent_inode_no, child_name);

    if (r != FS_OK)
    {
        if (has_subdirectories)
        {
            return FS_INVALID_PATH;
        }
        else
        {
            parent_inode_no = EXT2_ROOT_INO;
            strcpy(child_name, path);
            if (child_name[0] == '/') strcpy(child_name, path + 1);
        }
    }

    uint32_t name_len = strlen(child_name);
    if (name_len == 0 || name_len > 255) return FS_INVALID_PATH;

    ext2_inode_t dummy_inode;
    uint32_t dummy_inode_no = 0;

    if (ext2_lookup_in_dir(vol, parent_inode_no, child_name, &dummy_inode, &dummy_inode_no) == FS_OK)
    {
        return FS_ALREADY_EXISTS;
    }

    uint32_t new_inode_no = 0;
    r = ext2_alloc_inode(vol, 0, &new_inode_no);
    if (r != FS_OK) return r;

    ext2_inode_t new_inode;
    memset(&new_inode, 0, sizeof(ext2_inode_t));

    new_inode.i_mode = 0x81A4;
    new_inode.i_links_count = 1;
    new_inode.i_size = 0;
    new_inode.i_blocks = 0;
    new_inode.i_ctime = 0x6A8D8447;
    new_inode.i_mtime = 0x6A8D8447;

    //Unix DAC:
    //Владелец нового файла — креды активной задачи (uid NOBODY или контекст ядра -
    //системный владелец 0).
    //Файл, созданный юзером, принадлежит ему, а не абстрактному root
    if (api_ptr->get_current_cred)
    {
        const fs_cred_t *cred = api_ptr->get_current_cred();
        if (cred && cred->uid != FS_UID_NOBODY)
        {
            new_inode.i_uid = (uint16_t)cred->uid;
            new_inode.i_gid = (uint16_t)cred->gid;
        }
    }

    r = ext2_write_inode(vol, new_inode_no, &new_inode);
    if (r != FS_OK) return r;

    ext2_inode_t parent_inode;
    r = ext2_read_inode(vol, parent_inode_no, &parent_inode);
    if (r != FS_OK) return r;

    (void)parent_inode;   //блоки каталога читает ext2_dir_add_entry

    //Запись в каталог: slack последней записи последнего блока,
    //при нехватке - рост каталога (новый блок + запись на весь блок).
    //1 в старшем байте name_len - EXT2_FT_REG (тип записи - файл)
    return ext2_dir_add_entry(vol, parent_inode_no, child_name, new_inode_no, 1);
}


int ext2_open(void *vol_ptr, const char *name, uint32_t flags)
{
    if (!vol_ptr || !name) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    //api_ptr->debug1 = vol->drive;

    //Особый случай: Открытие корневого каталога "/"
    if (name[0] == '/' && name[1] == '\0')
    {
        for (int fd = 0; fd < EXT2_MAX_OPEN_FILES; fd++)
        {
            if (ext2_files_ptr[fd].used == 0)
            {
                ext2_files_ptr[fd].used = 1;
                ext2_files_ptr[fd].vol = vol;
                ext2_files_ptr[fd].inode_no = EXT2_ROOT_INO;
                ext2_files_ptr[fd].position = 0;
                ext2_files_ptr[fd].attributes = 0x4000; // Маска каталога

                int r = ext2_read_inode(vol, EXT2_ROOT_INO, &ext2_files_ptr[fd].inode);
                if (r != FS_OK)
                {
                    ext2_files_ptr[fd].used = 0;
                    return r;
                }

                ext2_files_ptr[fd].file_size = ext2_files_ptr[fd].inode.i_size;
                return fd;
            }
        }
        return FS_TOO_MANY;
    }

    //Разбор пути и поиск файла в любом каталоге
    uint32_t parent_inode_no = EXT2_ROOT_INO;
    char child_name[256];

    //Проверяем, есть ли вообще слэш в пути (кроме ведущего)
    const char *slash_check = name;
    if (*slash_check == '/') slash_check++;

    bool has_subdirectories = false;
    while (*slash_check != '\0')
    {
        if (*slash_check == '/')
        {
            has_subdirectories = true;
            break;
        }
        slash_check++;
    }

    //Вызываем парсер пути, чтобы найти инод родительской папки
    int r = ext2_find_parent_inode(vol, name, &parent_inode_no, child_name);
    if (r != FS_OK)
    {
        if (has_subdirectories)
        {
            //Если промежуточный каталог из пути не найден — возвращаем ошибку
            return FS_NOT_FOUND;
        }
        else
        {
            //Слэшей в пути не было (просто имя), значит файл должен быть в корне
            parent_inode_no = EXT2_ROOT_INO;
            strcpy(child_name, name);
            if (child_name[0] == '/') strcpy(child_name, name + 1);
        }
    }

    ext2_inode_t found_inode;
    uint32_t found_inode_no = 0;

    //Ищем файл строго внутри найденного родительского каталога
    r = ext2_lookup_in_dir(vol, parent_inode_no, child_name, &found_inode, &found_inode_no);

    if (r == FS_NOT_FOUND && (flags & FS_OPEN_CREATE))
    {
        int touch_res = ext2_touch(vol, name);
        if (touch_res != FS_OK) return touch_res;

        r = ext2_lookup_in_dir(vol, parent_inode_no, child_name, &found_inode, &found_inode_no);
    }

    if (r != FS_OK) return r; //Возвращаем код ошибки (например, FS_NOT_FOUND), если файл не существует

    //uint16_t ftype = found_inode.i_mode & 0xF000;
    //bool is_dir = (ftype == 0x4000);
    bool is_dir = (found_inode.i_mode & 0xF000) == 0x4000;
    if (flags & FS_OPEN_WRITE)
    {
        //Каталог на запись не открываем
        if (is_dir)
        {
            return FS_ACCESS_DENIED;
        }
        //Unix DAC:
        //Право WRITE проверяет VFS (vfs_check_perm) по uid/gid задачи;
        //бит 0x0080 как был, так и остаётся просто источником FS_ATTR_READONLY в stat
    }

    if ((flags & FS_OPEN_TRUNCATE) && !(flags & FS_OPEN_WRITE))
    {
        return FS_ACCESS_DENIED;
    }

    if (flags & FS_OPEN_TRUNCATE)
    {
        if (is_dir)
        {
            //TRUNCATE на каталоге — молча игнорируем
        }
        else
        {
            int tr = ext2_truncate_inode(vol, found_inode_no, &found_inode);
            if (tr != FS_OK) return tr;
        }
    }

    //Ищем свободное место в глобальной таблице открытых файлов EXT2
    for (int fd = 0; fd < EXT2_MAX_OPEN_FILES; fd++)
    {
        if (ext2_files_ptr[fd].used == 0)
        {
            ext2_files_ptr[fd].used = 1;
            ext2_files_ptr[fd].vol = vol;
            ext2_files_ptr[fd].inode_no = found_inode_no;
            ext2_files_ptr[fd].file_size = found_inode.i_size;
            ext2_files_ptr[fd].position = 0; //Указатель смещения сбрасываем в 0

            //Сохраняем маску атрибутов (i_mode содержит тип файла, например 0x8000 или 0x4000)
            ext2_files_ptr[fd].attributes = found_inode.i_mode;

            //Копируем полную структуру инода для последующих функций чтения/записи
            memcpy(&ext2_files_ptr[fd].inode, &found_inode, sizeof(ext2_inode_t));

            return fd;
        }
    }

    return FS_TOO_MANY;
}



int ext2_close(int fd)
{
    if (fd < 0 || fd >= EXT2_MAX_OPEN_FILES) return FS_IO_ERROR;
    //if (ext2_files_ptr[fd].used == 0) return FS_IO_ERROR;

    ext2_files_ptr[fd].used = 0;
    return FS_OK;
}


int ext2_seek(int fd, uint32_t position)
{
    if (fd < 0 || fd >= EXT2_MAX_OPEN_FILES) return FS_IO_ERROR;
    ext2_file_t *file = &ext2_files_ptr[fd];
    if (file->used == 0) return FS_IO_ERROR;

    //Запрещаем выходить за границы размера файла
    if (position > file->file_size)
    {
        file->position = file->file_size;
    }
    else
    {
        file->position = position;
    }

    return FS_OK;
}


int ext2_tell(int fd)
{
    if (fd < 0 || fd >= EXT2_MAX_OPEN_FILES) return FS_IO_ERROR;
    ext2_file_t *file = &ext2_files_ptr[fd];
    if (file->used == 0) return FS_IO_ERROR;

    return (int)file->position;
}


int ext2_readdir(int dir, fs_dirent_t *entry)
{
    if (dir < 0 || dir >= EXT2_MAX_OPEN_FILES || !entry) return FS_IO_ERROR;

    ext2_file_t *file = &ext2_files_ptr[dir];
    if (file->used == 0) return FS_IO_ERROR;
    if ((file->attributes & 0x4000) == 0) return FS_ACCESS_DENIED;

    uint32_t block_size = file->vol->block_size;

    uint8_t *dir_buf = (uint8_t *)api_ptr->malloc_ptr(block_size);
    if (!dir_buf) return FS_IO_ERROR;

    while (file->position < file->file_size)
    {
        uint32_t file_block_index = file->position / block_size;
        uint32_t offset_in_block = file->position % block_size;

        if (file_block_index >= 12)
        {
            api_ptr->free_ptr(dir_buf);
            return FS_NOT_FOUND;
        }
        uint32_t phys_block = file->inode.i_block[file_block_index];
        if (phys_block == 0)
        {
            file->position = (file_block_index + 1) * block_size;
            continue;
        }
        //Вычитываем свежий блок каталога с жесткого диска в кучу ядра
        int r = ext2_read_block(file->vol, phys_block, dir_buf);
        if (r != FS_OK)
        {
            api_ptr->free_ptr(dir_buf);
            return r;
        }
        //Накладываем структуру на текущее смещение внутри вычитанного буфера
        ext2_dir_entry_t *ext2_entry = (ext2_dir_entry_t *)(dir_buf + offset_in_block);

        // Защита от зацикливания (битый образ ФС)
        if (ext2_entry->rec_len == 0)
        {
            api_ptr->free_ptr(dir_buf);
            return FS_CORRUPTED;
        }
        uint32_t name_start_offset = offset_in_block + 8;
        uint32_t real_name_len = ext2_entry->name_len & 0xFF;
        if (real_name_len > 255) real_name_len = 255;

        //Сразу шагаем по позиции файла вперед на размер всей записи
        file->position += ext2_entry->rec_len;

        //Если инод равен 0 — файл удален в ФС, шагаем дальше по циклу
        if (ext2_entry->inode == 0)
        {
            continue;
        }

        //Заполняем структуру ответа для VFS ядра
        entry->inode = ext2_entry->inode;

        //Копируем имя из жестко вычисленного смещения плоского массива dir_buf наружу в ядро
        memcpy(entry->name, &dir_buf[name_start_offset], real_name_len);
        entry->name[real_name_len] = '\0'; /* Закрываем строку нулем */

        entry->type = 0; // Обычный файл по умолчанию

        //Проверяем байты прямо из плоского массива dir_buf
        if (real_name_len == 1 && dir_buf[name_start_offset] == '.')
        {
            entry->name[0] = '.';
            entry->name[1] = '\0';
            entry->type = FS_ATTR_DIRECTORY;
            entry->attributes = FS_ATTR_DIRECTORY;
            entry->size = 0;
        }
        else if (real_name_len == 2 && dir_buf[name_start_offset] == '.' && dir_buf[name_start_offset + 1] == '.')
        {
            entry->name[0] = '.';
            entry->name[1] = '.';
            entry->name[2] = '\0';
            entry->type = FS_ATTR_DIRECTORY;
            entry->attributes = FS_ATTR_DIRECTORY;
            entry->size = 0;
        }
        else
        {
            uint32_t attrs = 0;
            uint32_t size_val = 0;

            uint8_t ext2_type = (ext2_entry->name_len >> 8) & 0xFF;
            if (ext2_type == 2)
            {
                attrs |= FS_ATTR_DIRECTORY;
            }
            else
            {
                ext2_inode_t temp_inode;
                if (ext2_read_inode(file->vol, ext2_entry->inode, &temp_inode) == FS_OK)
                {
                    if ((temp_inode.i_mode & 0xF000) == 0x4000)
                    {
                        attrs |= FS_ATTR_DIRECTORY;
                    }
                    size_val = temp_inode.i_size;
                }
            }
            entry->attributes = attrs;
            entry->type       = attrs ? FS_ATTR_DIRECTORY : 0;
            entry->size       = size_val;
        }

        api_ptr->free_ptr(dir_buf);
        return FS_OK;
    }

    api_ptr->free_ptr(dir_buf);
    return FS_NOT_FOUND; //Каталог полностью прочитан, файлов больше нет
}


int ext2_stat(void *vol_ptr, const char *path, fs_stat_t *st)
{
    if (!vol_ptr || !path || !st) return FS_IO_ERROR;

    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    //Особый случай - запрос информации о корневом каталоге "/"
    if (path[0] == '/' && path[1] == '\0')
    {
        ext2_inode_t root_inode;
        int r = ext2_read_inode(vol, EXT2_ROOT_INO, &root_inode);
        if (r != FS_OK) return r;

        st->size = root_inode.i_size;
        st->attributes = FS_ATTR_DIRECTORY;
        st->create_time = root_inode.i_ctime;
        st->modify_time = root_inode.i_mtime;
        return FS_OK;
    }

    //Разбор пути для нахождения вложенного элемента
    uint32_t parent_inode_no = EXT2_ROOT_INO;
    char child_name[256];

    //Проверяем, есть ли вообще слэш в пути (кроме ведущего)
    const char *slash_check = path;
    if (*slash_check == '/') slash_check++;

    bool has_subdirectories = false;
    while (*slash_check != '\0')
    {
        if (*slash_check == '/')
        {
            has_subdirectories = true;
            break;
        }
        slash_check++;
    }

    //Вызываем парсер пути, чтобы найти инод родительской папки
    int r = ext2_find_parent_inode(vol, path, &parent_inode_no, child_name);
    if (r != FS_OK)
    {
        if (has_subdirectories)
        {
            //Если промежуточный каталог из пути не найден — возвращаем ошибку
            return FS_NOT_FOUND;
        }
        else
        {
            //Слэшей в пути не было (просто имя), значит файл должен быть в корне
            parent_inode_no = EXT2_ROOT_INO;
            strcpy(child_name, path);
            if (child_name[0] == '/') strcpy(child_name, path + 1);
        }
    }

    ext2_inode_t inode;
    uint32_t inode_no = 0;

    //Ищем целевой элемент строго внутри найденного родительского каталога
    r = ext2_lookup_in_dir(vol, parent_inode_no, child_name, &inode, &inode_no);
    if (r != FS_OK) return r;

    //Заполняем размер файла/каталога наружу в VFS ядра
    st->size = inode.i_size;

    //Декодируем Unix-атрибуты/маски EXT2 (i_mode) в маски вашей VFS
    st->attributes = 0;

    //Проверяем биты типа файла в i_mode
    if ((inode.i_mode & 0xF000) == 0x4000)
    {
        st->attributes |= FS_ATTR_DIRECTORY; //Папка (S_IFDIR)
    }

    //Проверяем флаги прав на чтение (DOS-аналог Read-Only — это отсутствие прав на запись владельцу)
    if (!(inode.i_mode & 0x0080))
    {
        st->attributes |= FS_ATTR_READONLY;
    }

    //Копируем 32-битные Unix Timestamp временные метки напрямую наружу
    st->create_time = inode.i_ctime; //Время создания (или изменения инода)
    st->modify_time = inode.i_mtime; //Время последней модификации данных

    return FS_OK;
}


int ext2_read(int fd, void *buffer, uint32_t size)
{
    if (fd < 0 || fd >= EXT2_MAX_OPEN_FILES) return FS_IO_ERROR;
    ext2_file_t *file = &ext2_files_ptr[fd];
    if (file->used == 0 || !buffer || size == 0) return 0;

    //Защита от чтения за пределами файла
    if (file->position >= file->file_size) return 0;
    if (file->position + size > file->file_size)
    {
        size = file->file_size - file->position;
    }

    uint8_t *dst = (uint8_t *)buffer;
    uint32_t bytes_read = 0;
    uint32_t remaining = size;
    uint32_t block_size = file->vol->block_size;

    uint8_t *block_buf = (uint8_t *)api_ptr->malloc_ptr(block_size);
    uint32_t *indirect_buf = (uint32_t *)api_ptr->malloc_ptr(block_size);

    if (!block_buf || !indirect_buf)
    {
        if (block_buf) api_ptr->free_ptr(block_buf);
        if (indirect_buf) api_ptr->free_ptr(indirect_buf);
        return 0;
    }

    uint32_t ptrs = block_size / 4; //Количество указателей в одном блоке (например, 256)

    while (remaining > 0)
    {
        uint32_t file_block_index = file->position / block_size;
        uint32_t offset_in_block = file->position % block_size;

        uint32_t available_in_block = block_size - offset_in_block;
        uint32_t to_copy = remaining;
        if (remaining > available_in_block) to_copy = available_in_block;

        uint32_t phys_block = 0;

        //Прямая адресация (0 .. 11)
        if (file_block_index < 12)
        {
            phys_block = file->inode.i_block[file_block_index];
        }
        //Одинарная косвенная адресация
        else if (file_block_index < 12 + ptrs)
        {
            uint32_t table1 = file->inode.i_block[12];
            if (table1 != 0)
            {
                if (ext2_read_block(file->vol, table1, (uint8_t *)indirect_buf) == FS_OK)
                {
                    phys_block = indirect_buf[file_block_index - 12];
                }
            }
        }
        //Двойная косвенная адресация
        else if (file_block_index < 12 + ptrs + (ptrs * ptrs))
        {
            uint32_t table2 = file->inode.i_block[13];
            if (table2 != 0)
            {
                uint32_t rel_idx = file_block_index - 12 - ptrs;
                uint32_t i1 = rel_idx / ptrs;
                uint32_t i2 = rel_idx % ptrs;

                if (ext2_read_block(file->vol, table2, (uint8_t *)indirect_buf) == FS_OK)
                {
                    uint32_t table1 = indirect_buf[i1];
                    if (table1 != 0 && ext2_read_block(file->vol, table1, (uint8_t *)indirect_buf) == FS_OK)
                    {
                        phys_block = indirect_buf[i2];
                    }
                }
            }
        }
        //Тройная косвенная адресация
        else
        {
            uint32_t table3 = file->inode.i_block[14];
            if (table3 != 0)
            {
                uint32_t rel_idx = file_block_index - 12 - ptrs - (ptrs * ptrs);
                uint32_t i1 = rel_idx / (ptrs * ptrs);
                uint32_t i2 = (rel_idx % (ptrs * ptrs)) / ptrs;
                uint32_t i3 = rel_idx % ptrs;

                if (ext2_read_block(file->vol, table3, (uint8_t *)indirect_buf) == FS_OK)
                {
                    uint32_t table2 = indirect_buf[i1];
                    if (table2 != 0 && ext2_read_block(file->vol, table2, (uint8_t *)indirect_buf) == FS_OK)
                    {
                        uint32_t table1 = indirect_buf[i2];
                        if (table1 != 0 && ext2_read_block(file->vol, table1, (uint8_t *)indirect_buf) == FS_OK)
                        {
                            phys_block = indirect_buf[i3];
                        }
                    }
                }
            }
        }

        //Чтение блока данных
        if (phys_block == 0)
        {
            memset(dst + bytes_read, 0, to_copy); //Разреженный кусок файла
        }
        else
        {
            int r = ext2_read_block(file->vol, phys_block, block_buf);
            if (r != FS_OK)
            {
                api_ptr->free_ptr(block_buf);
                api_ptr->free_ptr(indirect_buf);
                return r;
            }
            memcpy(dst + bytes_read, block_buf + offset_in_block, to_copy);
        }

        file->position += to_copy;
        bytes_read += to_copy;
        remaining -= to_copy;
    }

    api_ptr->free_ptr(block_buf);
    api_ptr->free_ptr(indirect_buf);

    return (int)bytes_read;
}

int ext2_write(int fd, const void *buffer, uint32_t size)
{
    if (fd < 0 || fd >= EXT2_MAX_OPEN_FILES) return FS_TOO_MANY;
    ext2_file_t *file = &ext2_files_ptr[fd];
    if (file->used == 0 || !buffer || size == 0) return 0;

    if ((file->attributes & 0xF000) == 0x4000) return FS_ACCESS_DENIED;
    //Unix DAC:
    //Право WRITE проверено VFS при открытии (vfs_check_perm),
    //здесь остаётся только запрет каталогов

    uint32_t block_size = file->vol->block_size;
    const uint8_t *src = (const uint8_t *)buffer;
    uint32_t bytes_written = 0;
    uint32_t remaining = size;

    uint8_t *block_buf = (uint8_t *)api_ptr->malloc_ptr(block_size);
    uint32_t *indirect_buf = (uint32_t *)api_ptr->malloc_ptr(block_size);

    if (!block_buf || !indirect_buf)
    {
        if (block_buf) api_ptr->free_ptr(block_buf);
        if (indirect_buf) api_ptr->free_ptr(indirect_buf);
        return FS_IO_ERROR;
    }

    uint32_t ptrs = block_size / 4;
    uint32_t sectors_per_block = block_size / 512;

    while (remaining > 0)
    {
        uint32_t file_block_index = file->position / block_size;
        uint32_t offset_in_block = file->position % block_size;

        uint32_t phys_block = 0;
        bool is_new_block = false;

        //Запись прямых блоков (0 .. 11)
        if (file_block_index < 12)
        {
            phys_block = file->inode.i_block[file_block_index];
            if (phys_block == 0)
            {
                uint32_t new_block = 0;
                if (ext2_alloc_block(file->vol, 0, &new_block) != FS_OK) break;
                file->inode.i_block[file_block_index] = new_block;
                phys_block = new_block;
                file->inode.i_blocks += sectors_per_block;
                is_new_block = true;
            }
        }
        //Запись с одинарной косвенностью
        else if (file_block_index < 12 + ptrs)
        {
            uint32_t table1 = file->inode.i_block[12];
            if (table1 == 0)
            {
                if (ext2_alloc_block(file->vol, 0, &table1) != FS_OK) break;
                file->inode.i_block[12] = table1;
                file->inode.i_blocks += sectors_per_block;
                memset((uint8_t *)indirect_buf, 0, block_size);
                ext2_write_block(file->vol, table1, (uint8_t *)indirect_buf);
            }

            if (ext2_read_block(file->vol, table1, (uint8_t *)indirect_buf) != FS_OK) break;
            uint32_t idx = file_block_index - 12;
            phys_block = indirect_buf[idx];

            if (phys_block == 0)
            {
                if (ext2_alloc_block(file->vol, 0, &phys_block) != FS_OK) break;
                indirect_buf[idx] = phys_block;
                file->inode.i_blocks += sectors_per_block;
                is_new_block = true;
                ext2_write_block(file->vol, table1, (uint8_t *)indirect_buf);
            }
        }
        //Запись с двойной косвенностью
        else if (file_block_index < 12 + ptrs + (ptrs * ptrs))
        {
            uint32_t table2 = file->inode.i_block[13];
            if (table2 == 0)
            {
                if (ext2_alloc_block(file->vol, 0, &table2) != FS_OK) break;
                file->inode.i_block[13] = table2;
                file->inode.i_blocks += sectors_per_block;
                memset((uint8_t *)indirect_buf, 0, block_size);
                ext2_write_block(file->vol, table2, (uint8_t *)indirect_buf);
            }

            uint32_t rel_idx = file_block_index - 12 - ptrs;
            uint32_t i1 = rel_idx / ptrs;
            uint32_t i2 = rel_idx % ptrs;

            if (ext2_read_block(file->vol, table2, (uint8_t *)indirect_buf) != FS_OK) break;
            uint32_t table1 = indirect_buf[i1];

            if (table1 == 0)
            {
                if (ext2_alloc_block(file->vol, 0, &table1) != FS_OK) break;
                indirect_buf[i1] = table1;
                ext2_write_block(file->vol, table2, (uint8_t *)indirect_buf);

                uint32_t *temp_buf = (uint32_t *)api_ptr->malloc_ptr(block_size);
                if (temp_buf)
                {
                    memset(temp_buf, 0, block_size);
                    ext2_write_block(file->vol, table1, (uint8_t *)temp_buf);
                    api_ptr->free_ptr(temp_buf);
                }
            }

            if (ext2_read_block(file->vol, table1, (uint8_t *)indirect_buf) != FS_OK) break;
            phys_block = indirect_buf[i2];

            if (phys_block == 0)
            {
                if (ext2_alloc_block(file->vol, 0, &phys_block) != FS_OK) break;
                indirect_buf[i2] = phys_block;
                file->inode.i_blocks += sectors_per_block;
                is_new_block = true;
                ext2_write_block(file->vol, table1, (uint8_t *)indirect_buf);
            }
        }

        //Запись данных в физический блок (Read-Modify-Write)
        uint32_t available_in_block = block_size - offset_in_block;
        uint32_t to_write = remaining;
        if (remaining > available_in_block) to_write = available_in_block;

        if (offset_in_block == 0 && to_write == block_size)
        {
            memcpy(block_buf, src + bytes_written, block_size);
            if (ext2_write_block(file->vol, phys_block, block_buf) != FS_OK) break;
        }
        else if (is_new_block)
        {
            memset(block_buf, 0, block_size);
            memcpy(block_buf + offset_in_block, src + bytes_written, to_write);
            if (ext2_write_block(file->vol, phys_block, block_buf) != FS_OK) break;
        }
        else
        {
            if (ext2_read_block(file->vol, phys_block, block_buf) != FS_OK) break;
            memcpy(block_buf + offset_in_block, src + bytes_written, to_write);
            if (ext2_write_block(file->vol, phys_block, block_buf) != FS_OK) break;
        }

        file->position += to_write;
        bytes_written += to_write;
        remaining -= to_write;

        if (file->position > file->inode.i_size)
        {
            file->inode.i_size = file->position;
            file->file_size = file->position;
        }
    }

    ext2_write_inode(file->vol, file->inode_no, &file->inode);

    api_ptr->free_ptr(block_buf);
    api_ptr->free_ptr(indirect_buf);

    return (int)bytes_written;
}




int ext2_mkdir(void *vol_ptr, const char *path)
{
    if (!vol_ptr || !path) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    uint32_t parent_inode_no = EXT2_ROOT_INO;
    char child_name[256];

    const char *slash_check = path;
    if (*slash_check == '/') slash_check++;

    bool has_subdirectories = false;
    while (*slash_check != '\0')
    {
        if (*slash_check == '/')
        {
            has_subdirectories = true;
            break;
        }
        slash_check++;
    }

    int r = ext2_find_parent_inode(vol, path, &parent_inode_no, child_name);
    if (r != FS_OK)
    {
        if (has_subdirectories) return FS_INVALID_PATH;
        else
        {
            parent_inode_no = EXT2_ROOT_INO;
            strcpy(child_name, path);
            if (child_name[0] == '/') strcpy(child_name, path + 1);
        }
    }

    ext2_inode_t parent_inode;
    r = ext2_read_inode(vol, parent_inode_no, &parent_inode);
    if (r != FS_OK) return r;

    ext2_inode_t dummy_inode;
    uint32_t dummy_inode_no;
    if (ext2_lookup_in_dir(vol, parent_inode_no, child_name, &dummy_inode, &dummy_inode_no) == FS_OK)
    {
        return -2;
    }

    uint32_t new_inode_no = 0;
    r = ext2_alloc_inode(vol, 0, &new_inode_no);
    if (r != FS_OK) return r;

    uint32_t new_block_no = 0;
    r = ext2_alloc_block(vol, 0, &new_block_no);
    if (r != FS_OK) return r;

    uint8_t *block_buf = (uint8_t *)api_ptr->malloc_ptr(vol->block_size);
    if (!block_buf) return FS_IO_ERROR;
    memset(block_buf, 0, vol->block_size);

    uint32_t offset = 0;

    //Запись 1: "."
    ext2_dir_entry_t *dot = (ext2_dir_entry_t *)(block_buf + offset);
    dot->inode = new_inode_no;
    dot->name_len = 1;
    dot->rec_len = 12;
    dot->name[0] = '.';

    offset += dot->rec_len;

    //Запись 2: ".."
    ext2_dir_entry_t *dotdot = (ext2_dir_entry_t *)(block_buf + offset);
    dotdot->inode = parent_inode_no;
    dotdot->name_len = 2;
    dotdot->rec_len = vol->block_size - offset;
    dotdot->name[0] = '.';
    dotdot->name[1] = '.';

    r = ext2_write_block(vol, new_block_no, block_buf);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(block_buf);
        return r;
    }

    ext2_inode_t new_inode;
    memset(&new_inode, 0, sizeof(ext2_inode_t));
    new_inode.i_mode = EXT2_S_IFDIR | 0755;
    new_inode.i_size = vol->block_size;
    new_inode.i_links_count = 2;
    new_inode.i_blocks = vol->sectors_per_block;
    new_inode.i_block[0] = new_block_no;

    //Unix DAC: Владелец нового каталога — креды активной задачи
    if (api_ptr->get_current_cred)
    {
        const fs_cred_t *cred = api_ptr->get_current_cred();
        if (cred && cred->uid != FS_UID_NOBODY)
        {
            new_inode.i_uid = (uint16_t)cred->uid;
            new_inode.i_gid = (uint16_t)cred->gid;
        }
    }

    r = ext2_write_inode(vol, new_inode_no, &new_inode);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(block_buf);
        return r;
    }

    //Запись о новом каталоге в родителе: slack последней записи последнего
    //блока, при нехватке - рост каталога (новый блок + запись на весь блок).
    //Раньше append работал только с i_block[0] и без проверки slack -
    //при плотном блоке rec_len новой записи уходил в минус (uint16 -> мусор)
    r = ext2_dir_add_entry(vol, parent_inode_no, child_name, new_inode_no, EXT2_FT_DIR);
    api_ptr->free_ptr(block_buf);
    if (r != FS_OK) return r;

    //Родитель получил +1 подкаталог.
    //Перечитываем инод: если ext2_dir_add_entry растила каталог, на диске уже
    //новые i_block[]/i_size - инкремент по устаревшей копии их затирал бы
    r = ext2_read_inode(vol, parent_inode_no, &parent_inode);
    if (r != FS_OK) return r;

    parent_inode.i_links_count++;
    r = ext2_write_inode(vol, parent_inode_no, &parent_inode);

    return r;
}


int ext2_unlink(void *vol_ptr, const char *path)
{
    if (!vol_ptr || !path) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    uint32_t parent_inode_no = EXT2_ROOT_INO;
    char child_name[256];

    const char *slash_check = path;
    if (*slash_check == '/') slash_check++;

    bool has_subdirectories = false;
    while (*slash_check != '\0')
    {
        if (*slash_check == '/')
        {
            has_subdirectories = true;
            break;
        }
        slash_check++;
    }

    int r = ext2_find_parent_inode(vol, path, &parent_inode_no, child_name);
    if (r != FS_OK)
    {
        if (has_subdirectories)
        {
            return FS_NOT_FOUND;
        }
        else
        {
            parent_inode_no = EXT2_ROOT_INO;
            strcpy(child_name, path);
            if (child_name[0] == '/') strcpy(child_name, path + 1);
        }
    }

    ext2_inode_t file_inode;
    uint32_t file_inode_no = 0;
    r = ext2_lookup_in_dir(vol, parent_inode_no, child_name, &file_inode, &file_inode_no);
    if (r != FS_OK) return FS_NOT_FOUND;

    if ((file_inode.i_mode & 0xF000) == 0x4000) return FS_ACCESS_DENIED;

    uint8_t *bitmap_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
    if (!bitmap_buf) return FS_IO_ERROR;
    memset(bitmap_buf, 0, 4096);

    uint8_t *bg_desc_bytes = vol->bg_desc_table + (0 * 32);
    uint32_t block_bitmap_no = *(uint32_t *)(bg_desc_bytes + 0);

    for (int b = 0; b < 12; b++)
    {
        if (file_inode.i_block[b] == 0) continue;
        int r_free = ext2_free_single_block(vol, file_inode.i_block[b]);
        if (r_free < 0) break;
    }
    if (file_inode.i_block[12]) ext2_free_block_tree(vol, file_inode.i_block[12], 1);
    if (file_inode.i_block[13]) ext2_free_block_tree(vol, file_inode.i_block[13], 2);
    if (file_inode.i_block[14]) ext2_free_block_tree(vol, file_inode.i_block[14], 3);

    uint32_t inode_bitmap_no = *(uint32_t *)(bg_desc_bytes + 4);
    if (inode_bitmap_no != 0)
    {
        r = ext2_read_block(vol, inode_bitmap_no, bitmap_buf);
        if (r == FS_OK)
        {
            uint32_t inode_idx = file_inode_no - 1;
            uint32_t byte_idx = inode_idx / 8;
            uint32_t bit_idx = inode_idx % 8;

            if (bitmap_buf[byte_idx] & (1 << bit_idx))
            {
                bitmap_buf[byte_idx] &= ~(1 << bit_idx);
                ext2_write_block(vol, inode_bitmap_no, bitmap_buf);
                uint16_t *free_inodes_ptr = (uint16_t *)(bg_desc_bytes + 14);
                (*free_inodes_ptr)++;
                vol->sb.s_free_inodes_count++;
            }
        }
    }

    ext2_inode_t zero_inode;
    memset(&zero_inode, 0, sizeof(ext2_inode_t));
    ext2_write_inode(vol, file_inode_no, &zero_inode);

    ext2_inode_t parent_inode;
    r = ext2_read_inode(vol, parent_inode_no, &parent_inode);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(bitmap_buf);
        return r;
    }

    uint32_t parent_block = parent_inode.i_block[0];
    r = ext2_read_block(vol, parent_block, bitmap_buf);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(bitmap_buf);
        return r;
    }

    uint32_t current_offset = 0;
    ext2_dir_entry_t *entry = NULL;
    ext2_dir_entry_t *prev_entry = NULL;
    bool record_deleted = false;

    while (current_offset < vol->block_size)
    {
        entry = (ext2_dir_entry_t *)(bitmap_buf + current_offset);
        if (entry->rec_len == 0) break;

        if (entry->inode == file_inode_no)
        {
            if (prev_entry != NULL)
            {
                prev_entry->rec_len += entry->rec_len;
                record_deleted = true;
                break;
            }
            else
            {
                entry->inode = 0;
                record_deleted = true;
                break;
            }
        }

        prev_entry = entry;
        current_offset += entry->rec_len;
    }

    if (record_deleted)
    {
        ext2_write_block(vol, parent_block, bitmap_buf);
    }

    //Возвращаем занятую страницу битовой карты куче ядра перед финализацией секторов
    api_ptr->free_ptr(bitmap_buf);

    uint32_t bgdt_block = (vol->block_size == 1024) ? 2 : 1;
    uint32_t bgdt_lba = vol->partition_start_lba + (bgdt_block * vol->sectors_per_block);
    uint32_t bgdt_size_bytes = vol->groups_count * sizeof(ext2_bg_desc_t);
    uint32_t bgdt_sectors = (bgdt_size_bytes + 512 - 1) / 512;
    ext2_disk_write_sectors_via(vol, bgdt_lba, bgdt_sectors, vol->bg_desc_table);

    uint32_t sb_lba = vol->partition_start_lba + 2;
    uint8_t *sb_save_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
    if (sb_save_buf)
    {
        r = ext2_disk_read_sectors_via(vol, sb_lba, 2, sb_save_buf);
        if (r == FS_OK)
        {
            memcpy(sb_save_buf, &vol->sb, sizeof(ext2_superblock_t));
            ext2_disk_write_sectors_via(vol, sb_lba, 2, sb_save_buf);
        }
        api_ptr->free_ptr(sb_save_buf);
    }

    return FS_OK;
}


int ext2_rmdir(void *vol_ptr, const char *path)
{
    if (!vol_ptr || !path) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    uint32_t parent_inode_no = EXT2_ROOT_INO;
    char child_name[256];

    const char *slash_check = path;
    if (*slash_check == '/') slash_check++;

    bool has_subdirectories = false;
    while (*slash_check != '\0')
    {
        if (*slash_check == '/')
        {
            has_subdirectories = true;
            break;
        }
        slash_check++;
    }

    int r = ext2_find_parent_inode(vol, path, &parent_inode_no, child_name);
    if (r != FS_OK)
    {
        if (has_subdirectories)
        {
            return FS_NOT_FOUND;
        }
        else
        {
            parent_inode_no = EXT2_ROOT_INO;
            strcpy(child_name, path);
            if (child_name[0] == '/') strcpy(child_name, path + 1);
        }
    }

    ext2_inode_t dir_inode;
    uint32_t dir_inode_no = 0;
    r = ext2_lookup_in_dir(vol, parent_inode_no, child_name, &dir_inode, &dir_inode_no);
    if (r != FS_OK) return FS_NOT_FOUND;

    if ((dir_inode.i_mode & 0xF000) != 0x4000) return FS_ACCESS_DENIED;

    uint8_t *block_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
    if (!block_buf) return FS_IO_ERROR;
    memset(block_buf, 0, 4096);

    uint32_t dir_phys_block = dir_inode.i_block[0];

    if (dir_phys_block != 0)
    {
        r = ext2_free_single_block(vol, dir_phys_block);
        if (r < 0)
        {
            api_ptr->free_ptr(block_buf);
            return r;
        }
    }

    uint8_t *bg_desc_bytes = vol->bg_desc_table + (0 * 32);
    uint32_t block_bitmap_no = *(uint32_t *)(bg_desc_bytes + 0);

    if (dir_phys_block != 0 && block_bitmap_no != 0)
    {
        r = ext2_read_block(vol, block_bitmap_no, block_buf);
        if (r == FS_OK)
        {
            uint32_t block_idx = dir_phys_block - vol->sb.s_first_data_block;
            uint32_t byte_idx = block_idx / 8;
            uint32_t bit_idx = block_idx % 8;

            if (block_buf[byte_idx] & (1 << bit_idx))
            {
                block_buf[byte_idx] &= ~(1 << bit_idx);
                ext2_write_block(vol, block_bitmap_no, block_buf);

                uint16_t *free_blocks_ptr = (uint16_t *)(bg_desc_bytes + 12);
                (*free_blocks_ptr)++;
                vol->sb.s_free_blocks_count++;
            }
        }
    }

    uint32_t inode_bitmap_no = *(uint32_t *)(bg_desc_bytes + 4);
    if (inode_bitmap_no != 0)
    {
        r = ext2_read_block(vol, inode_bitmap_no, block_buf);
        if (r == FS_OK)
        {
            uint32_t inode_idx = dir_inode_no - 1;
            uint32_t byte_idx = inode_idx / 8;
            uint32_t bit_idx = inode_idx % 8;

            if (block_buf[byte_idx] & (1 << bit_idx))
            {
                block_buf[byte_idx] &= ~(1 << bit_idx);
                ext2_write_block(vol, inode_bitmap_no, block_buf);

                uint16_t *free_inodes_ptr = (uint16_t *)(bg_desc_bytes + 14);
                (*free_inodes_ptr)++;
                vol->sb.s_free_inodes_count++;
            }
        }
    }

    ext2_inode_t zero_inode;
    memset(&zero_inode, 0, sizeof(ext2_inode_t));
    ext2_write_inode(vol, dir_inode_no, &zero_inode);

    ext2_inode_t parent_inode;
    r = ext2_read_inode(vol, parent_inode_no, &parent_inode);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(block_buf);
        return r;
    }

    uint32_t parent_block = parent_inode.i_block[0];
    r = ext2_read_block(vol, parent_block, block_buf);
    if (r != FS_OK)
    {
        api_ptr->free_ptr(block_buf);
        return r;
    }

    uint32_t current_offset = 0;
    ext2_dir_entry_t *entry = NULL;
    ext2_dir_entry_t *prev_entry = NULL;
    bool record_deleted = false;

    while (current_offset < vol->block_size)
    {
        entry = (ext2_dir_entry_t *)(block_buf + current_offset);
        if (entry->rec_len == 0) break;

        if (entry->inode == dir_inode_no)
        {
            if (prev_entry != NULL)
            {
                prev_entry->rec_len += entry->rec_len;
                record_deleted = true;
                break;
            }
            else
            {
                entry->inode = 0;
                record_deleted = true;
                break;
            }
        }
        prev_entry = entry;
        current_offset += entry->rec_len;
    }

    if (record_deleted)
    {
        ext2_write_block(vol, parent_block, block_buf);
    }

    api_ptr->free_ptr(block_buf);

    if (parent_inode.i_links_count > 2)
    {
        parent_inode.i_links_count--;
        ext2_write_inode(vol, parent_inode_no, &parent_inode);
    }

    uint32_t bgdt_block = (vol->block_size == 1024) ? 2 : 1;
    uint32_t bgdt_lba = vol->partition_start_lba + (bgdt_block * vol->sectors_per_block);
    uint32_t bgdt_size_bytes = vol->groups_count * sizeof(ext2_bg_desc_t);
    uint32_t bgdt_sectors = (bgdt_size_bytes + 512 - 1) / 512;
    ext2_disk_write_sectors_via(vol, bgdt_lba, bgdt_sectors, vol->bg_desc_table);

    uint32_t sb_lba = vol->partition_start_lba + 2;
    uint8_t *sb_save_buf = (uint8_t *)api_ptr->malloc_ptr(4096);
    if (sb_save_buf)
    {
        r = ext2_disk_read_sectors_via(vol, sb_lba, 2, sb_save_buf);
        if (r == FS_OK)
        {
            memcpy(sb_save_buf, &vol->sb, sizeof(ext2_superblock_t));
            ext2_disk_write_sectors_via(vol, sb_lba, 2, sb_save_buf);
        }
        api_ptr->free_ptr(sb_save_buf);
    }

    return FS_OK;
}



int ext2_rename(void *vol_ptr, const char *oldpath, const char *newpath)
{
    if (!vol_ptr || !oldpath || !newpath) return FS_IO_ERROR;
    ext2_volume_t *vol = (ext2_volume_t *)vol_ptr;
    if (!vol->mounted) return FS_IO_ERROR;

    //Резолвим родителя и имя для oldpath
    uint32_t old_parent = EXT2_ROOT_INO;
    char old_child[256];
    int r = ext2_find_parent_inode(vol, oldpath, &old_parent, old_child);
    if (r != FS_OK)
    {
        const char *s = oldpath;
        if (*s == '/') s++;
        bool sub = false;
        while (*s)
        {
            if (*s == '/')
            {
                sub = true;
                break;
            }
            s++;
        }
        if (sub) return r;
        old_parent = EXT2_ROOT_INO;
        strcpy(old_child, oldpath);
        if (old_child[0] == '/') strcpy(old_child, oldpath + 1);
    }

    //Резолвим родителя и имя для newpath
    uint32_t new_parent = EXT2_ROOT_INO;
    char new_child[256];
    r = ext2_find_parent_inode(vol, newpath, &new_parent, new_child);
    if (r != FS_OK)
    {
        const char *s = newpath;
        if (*s == '/') s++;
        bool sub = false;
        while (*s)
        {
            if (*s == '/')
            {
                sub = true;
                break;
            }
            s++;
        }
        if (sub) return r;
        new_parent = EXT2_ROOT_INO;
        strcpy(new_child, newpath);
        if (new_child[0] == '/') strcpy(new_child, newpath + 1);
    }

    //Fast-path: только в одной и той же директории
    if (old_parent != new_parent) return FS_NOT_SUPPORTED;

    //Старый должен существовать
    ext2_inode_t old_inode;
    uint32_t old_inode_no = 0;
    r = ext2_lookup_in_dir(vol, old_parent, old_child, &old_inode, &old_inode_no);
    if (r != FS_OK) return r;

    //Приёмник не должен существовать (VFS при желании сначала unlink)
    ext2_inode_t tmp_inode;
    uint32_t tmp_inode_no = 0;
    if (ext2_lookup_in_dir(vol, new_parent, new_child, &tmp_inode, &tmp_inode_no) == FS_OK)
    {
        if (tmp_inode_no == old_inode_no) return FS_OK;
        return FS_NOT_SUPPORTED;
    }

    uint32_t name_len_old = strlen(old_child);
    uint32_t name_len_new = strlen(new_child);
    if (name_len_new == 0 || name_len_new > 255) return FS_INVALID_PATH;

    //Читаем родительский инод и ищем old entry по 12 прямым блокам
    ext2_inode_t parent_inode;
    r = ext2_read_inode(vol, old_parent, &parent_inode);
    if (r != FS_OK) return r;

    uint32_t block_size = vol->block_size;
    uint8_t *dir_buf = (uint8_t *)api_ptr->malloc_ptr(block_size);
    if (!dir_buf) return FS_IO_ERROR;

    bool done = false;
    for (int b = 0; b < 12 && !done; b++)
    {
        uint32_t block_no = parent_inode.i_block[b];
        if (block_no == 0) break;

        r = ext2_read_block(vol, block_no, dir_buf);
        if (r != FS_OK)
        {
            api_ptr->free_ptr(dir_buf);
            return r;
        }

        uint32_t offset = 0;
        while (offset < block_size)
        {
            ext2_dir_entry_t *entry = (ext2_dir_entry_t *)(dir_buf + offset);
            if (entry->rec_len == 0) break;

            uint32_t real_len = entry->name_len & 0xFF;
            if (entry->inode == old_inode_no && real_len == name_len_old &&
                    memcmp(entry->name, old_child, name_len_old) == 0)
            {

                //Имя должно уложиться в существующий rec_len
                uint32_t min_new = (8 + name_len_new + 3) & ~3;
                if (min_new <= entry->rec_len)
                {
                    //Меняем имя, сохраняем byte file type
                    uint16_t ft = entry->name_len & 0xFF00;
                    entry->name_len = (uint16_t)(name_len_new | ft);
                    memcpy(entry->name, new_child, name_len_new);

                    r = ext2_write_block(vol, block_no, dir_buf);
                    if (r != FS_OK)
                    {
                        api_ptr->free_ptr(dir_buf);
                        return r;
                    }
                    //ctime не трогаем — нет часов; поле логически неизменно
                    done = true;
                    break;
                }
            }
            offset += entry->rec_len;
        }
    }

    api_ptr->free_ptr(dir_buf);
    return done ? FS_OK : FS_NOT_SUPPORTED;
}



void relink_drive_id(uint32_t index, uint32_t id)
{
    //ext2_volumes_ptr[index].drive = id;
    if (index < EXT2_MAX_VOLUMES && ext2_vols[index]) ext2_vols[index]->drive = id;
}



int ext2_statfs(void *volume, fs_statfs_t *statfs)
{
    ext2_volume_t *vol = (ext2_volume_t *)volume;
    if (!vol || !statfs) return FS_IO_ERROR;
    if (!vol->mounted)   return FS_IO_ERROR;
    uint32_t log_bs = vol->sb.s_log_block_size;
    if (log_bs > 4) return FS_CORRUPTED;   //1024..16384, защита от мусора
    statfs->block_size   = 1024u << log_bs;
    statfs->total_blocks = vol->sb.s_blocks_count;
    statfs->free_blocks  = vol->sb.s_free_blocks_count;
    statfs->total_inodes = vol->sb.s_inodes_count;
    statfs->free_inodes  = vol->sb.s_free_inodes_count;
    return FS_OK;
}



void fs_init(struct boot_info *boot)
{

}


void driver_main(struct boot_info *boot)
{

    fs_init(boot);

    description_driver_api_t *descr_api_ptr = &descr_api;
    descr_api_ptr->type = DESCR_FILESYSTEM_DRIVER;

    api_ptr = &api;


    ext2_volumes_ptr = ext2_volumes;
    for(int i = 0 ; i < EXT2_MAX_VOLUMES; i++)
    {
        ext2_volumes_ptr[i].mounted = 0;
    }
    ext2_files_ptr = ext2_files;
    for(int i = 0 ; i < EXT2_MAX_OPEN_FILES; i++)
    {
        ext2_files_ptr[i].used = 0;
    }

    bg_desc_tables_ptr = bg_desc_tables;
    ext2_path_buffer_ptr = ext2_path_buffer;

    api_ptr->mount = ext2_mount;
    api_ptr->unmount = ext2_unmount;
    //Имя ФС для реестра драйверов (drv_user) и автомонтирования (amount.cfg)
    api_ptr->fs_name = "ext2";
    api_ptr->get_volume = ext2_get_volume;
    api_ptr->lookup = ext2_lookup;
    api_ptr->open = ext2_open;
    api_ptr->close = ext2_close;
    api_ptr->seek = ext2_seek;
    api_ptr->tell = ext2_tell;
    api_ptr->readdir = ext2_readdir;
    api_ptr->stat = ext2_stat;
    api_ptr->read = ext2_read;
    api_ptr->write = ext2_write;
    api_ptr->touch = ext2_touch;
    api_ptr->mkdir = ext2_mkdir;
    api_ptr->rmdir = ext2_rmdir;
    api_ptr->unlink = ext2_unlink;
    api_ptr->rename = ext2_rename;
    api_ptr->relink_drive_id = relink_drive_id;
    api_ptr->statfs = ext2_statfs;
    //Unix DAC:
    //ext2 хранит права (i_uid/i_gid/i_mode) — отдаём их VFS.
    //NULL (отсутствие get_perm, как у FAT12) означает том без прав
    api_ptr->get_perm = ext2_get_perm;
    //Смена прав/владельца (SYS_CHMOD/SYS_CHOWN)
    api_ptr->chmod = ext2_chmod;
    api_ptr->chown = ext2_chown;

    descr_api_ptr->struct_ptr = (void *)&api;

}


description_driver_api_t *driver_get_api(void)
{
    return &descr_api;
}


