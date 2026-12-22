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

#ifndef VFS_H
#define VFS_H

#include <stdint.h>
//#include "vfs.h"
#include "../drivers/include_drivers/drv_format.h"
#include "use_drivers.h"

#define VFS_MAX_MOUNTS     64
#define VFS_MAX_OPEN_FILES 32
#define VFS_PATH_MAX 4096

//VFS Statuses
#define VFS_STATUS_OK                   0
#define VFS_STATUS_ALREADY_EXISTS      -2
#define VFS_STATUS_ACCESS_DENIED       -5
#define VFS_STATUS_IO_ERROR            -6
#define VFS_STATUS_CORRUPTED           -7
#define VFS_STATUS_NOT_SUPPORTED       -8
#define VFS_STATUS_INVALID_HANDLE      -9
#define VFS_STATUS_TOO_MANY            -11

#define VFS_DRIVER_SIG                 -100

//Маски прав для vfs_check_perm (unix rwx-биты: 4=read, 2=write, 1=exec)
#define VFS_PERM_READ    4
#define VFS_PERM_WRITE   2
#define VFS_PERM_EXEC    1

typedef struct
{
    char            *mount_point;//[4096];
    fs_driver_api_t *driver;          //Указатель на структуру API конкретного драйвера
    void            *volume;          //Указатель на структуру физического тома (fat12_fs_t или ext2_volume_t)
    uint32_t         drive_id;        //Номер физического диска (0, 1...)
    bool             used;
    bool             no_perm;         //ФС без прав (driver->get_perm == NULL, FAT12):
                                      //все операции разрешены любому uid
} vfs_mount_t;


typedef struct
{
    vfs_mount_t *mount;    //Указатель на точку монтирования (какая ФС и какой том)
    int          driver_fd;//Реальный внутренний дескриптор файла внутри драйвера ФС
    uint32_t     flags;    //Флаги доступа (чтение/запись)
    bool         used;
    uint32_t nop;
} vfs_file_t;

extern vfs_file_t vfs_file_table[VFS_MAX_OPEN_FILES];

int vfs_mount(const char *mount_point, fs_driver_api_t *driver, uint32_t drive_id);
int vfs_unmount(uint32_t drive_id);
int vfs_open(const char *path, uint32_t flags);
int vfs_close(int vfs_fd);
int vfs_read(int vfs_fd, void *buffer, uint32_t size);
int vfs_write(int vfs_fd, const void *buffer, uint32_t size);
int vfs_seek(int vfs_fd, uint32_t position);
int vfs_tell(int vfs_fd);
int vfs_readdir(int vfs_fd, fs_dirent_t *entry);
int vfs_touch(const char *path);
int vfs_mkdir(const char *path);
int vfs_unlink(const char *path);
int vfs_rename(const char *oldpath, const char *newpath);
int vfs_rmdir(const char *path);
int vfs_stat(const char *path, fs_stat_t *st);
//Unix DAC: Смена прав/владельца пути (SYS_CHMOD/SYS_CHOWN).
//chmod - только rwx-биты (тип файла сохраняет драйвер);
//chown - uid/gid, FS_CHOWN_KEEP = не менять.
//Тома без прав (FAT12) -> VFS_STATUS_NOT_SUPPORTED
int vfs_chmod(const char *path, uint32_t mode);
int vfs_chown(const char *path, uint32_t uid, uint32_t gid);
void vfs_resolve_relative_path(const char *user_path, char *out_absolute_path);

//существующий VFS_STATUS_*
int vfs_get_mount_count(void);
int vfs_get_mount_info(int index, char *mount_point_out, uint32_t mp_max,
                       uint32_t *drive_id, const char **fs_name,
                       fs_statfs_t *statfs);

int vfs_init_system(void);
int vfs_shutdown_system(void);

//Unix DAC:
//Проверка прав текущей задачи к пути (абсолютному).
//Права берутся из ФС через driver->get_perm; тома без прав (FAT12), потоки ядра
//(TASK_DRIVER) и члены группы superuser проходят всегда.
//Возврат: VFS_STATUS_OK или VFS_STATUS_ACCESS_DENIED (код драйвера при ошибке пути)
int vfs_check_perm(const char *path, uint32_t need);

//Экспорт в ФС-драйверы (fs_driver_api_t.get_current_cred): креды активной задачи.
//Расположение uid/gid/su подряд в task_t позволяет отдать их одним указателем
const fs_cred_t *vfs_get_current_cred(void);

#endif
