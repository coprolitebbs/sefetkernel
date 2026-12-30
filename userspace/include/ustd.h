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

#ifndef USTD_H
#define USTD_H

//#define SEFET_OS

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "fileattrs.h"
#include "mount_structures.h"
#include "../../include-kernel/locale_types.h"

#define MAX_PROCESS_FDS 16

#define STDIN  0
#define STDOUT 1
#define STDERR 2

#define O_NONBLOCK 0x0004 //Битовая маска флага неблокирующего режима

#define INPUT_MODE_RAW    0
#define INPUT_MODE_COOKED 1


typedef struct
{
    char name[256];
    uint32_t id;
    uint32_t size;
    uint32_t attributes;
    uint32_t inode;
    uint32_t type;
} u_dirent_t;

typedef struct
{
    uint32_t size;
    uint32_t attributes;
    uint32_t create_time;
    uint32_t modify_time;
} u_stat_t;


//extern int main(void);
extern int main(int argc, char *argv[]);

//Обертки над системными вызовами ядра
void u_draw_char(uint32_t x, uint32_t y, char c, uint32_t color);
void u_draw_string(uint32_t x, uint32_t y, const char *str, uint32_t color);
void u_fill_screen(uint32_t color);
void yield(void);
void u_exit(void);
void* u_alloc_page(void);

//Самодельный printf
void u_printf(int x, int y, uint32_t color, const char *format, ...);

//Обертки для работы с файлами из Userspace
int open(const char *path, uint32_t flags);
int u_kbhit(void);
uint32_t u_read_scancode(void);
int u_read(int fd, void *buf, uint32_t count);
int u_write(int fd, const void *buf, uint32_t count);
int mkdir(const char *path);
int u_readdir(int fd, u_dirent_t *entry);
int close(int fd);
int unlink(const char *path);
int rename(const char *oldpath, const char *newpath);
int rmdir(const char *path);
void clear_screen(void);
void u_clear_tile(uint32_t x, uint32_t y, uint32_t color);
int u_spawn(const char *path, const char *cmdline);
int u_halt_os(void);
int u_wait_deity(int pid);
uint32_t get_ticks(void);
//Отладочная строка в COM-порт (SYS_COM_DEBUG)
int u_com_debug(const char *s);
int chdir(const char *path);
int getcwd(char *buf, uint32_t max_len);
int stat(const char *path, u_stat_t *st);
int seek(int fd, uint32_t position);
int tell(int fd);
int u_get_mount_count(void);
int u_get_mount_info(int idx, u_mount_info_t *out);

int set_wallpaper(const void *buffer, uint32_t size);
bool fileexists(const char *path);
bool directoryexists(const char *path);
int dup2(int oldfd, int newfd);
int u_kbd_set_mode(int mode);

uint32_t u_tty_get_flags(void);
void u_tty_set_flags(uint32_t new_flags, uint32_t mask);

//=== Вход в систему и креды ===
//SYS_LOGIN: Завершить вход (только из задачи с uid = UID_NOBODY — программа login).
int      u_login(uint32_t uid, uint32_t gid, uint32_t su);
uint32_t u_getuid(void);
uint32_t u_getgid(void);
uint32_t u_getsu(void);     //флаг суперпользователя текущей задачи
//SYS_GET_TTY_ID: Номер управляющего терминала текущей задачи
//(0 = системная консоль, >0 = терминал окна оконного менеджера)
uint32_t u_getttyid(void);

//SYS_CHUSER: Смена пользователя текущей задачи (команда chuser в shell).
//Аутентификация в ядре: 0 = успех, < 0 = неверное имя/пароль.
//Креды меняются у вызвавшей задачи и в сессии терминала.
int      u_chuser(const char *name, const char *pass);

//=== Учётная запись и права (Unix DAC) ===
//SYS_GETUSER: Имя текущего пользователя (ядро резолвит uid по users.cfg).
//buf заполняется именем с терминатором; возврат - длина имени (>=0) или
//-1 = не залогинен / uid вне users.cfg (загрузка без входа, например дискетка)
int      u_getuser(char *buf, uint32_t size);
//SYS_CHMOD: Смена прав пути (только rwx-биты, тип файла сохраняет драйвер).
//0 = успех, < 0 = отказ/нет прав/том без прав (FAT12)
int      u_chmod(const char *path, uint32_t mode);
//SYS_CHOWN: Смена владельца/группы пути (только su); CHOWN_KEEP = не менять
int      u_chown(const char *path, uint32_t uid, uint32_t gid);

int u_locale_get(void);
int u_locale_get_keymap(locale_keymap_t *out);
void u_get_console_geometry(uint32_t *cols, uint32_t *rows,uint32_t *cell_w, uint32_t *cell_h);
int  u_scroll_rect(int x, int y, int w, int h, int dy);
int  u_fb_blit(int x, int y, int w, int h, const void *src);

void printf(const char *format, ...);
int scanf(const char *format, ...);

uint32_t u_clipboard_size(void);
int      u_clipboard_get(void *buf, uint32_t max);
int      u_clipboard_set(const void *buf, uint32_t size);
void     u_clipboard_clear(void);

void u_get_console_pos(uint32_t *x, uint32_t *y);
//Управление курсором редактора строки:
//cmd 0 — спрятать курсор,
//cmd 1 — Привязка (мл.16 бит колонка / ст.16 бит строка) + смещение курсора в ячейках,
//cmd 2 — задать кодпойнт глифа курсора
void u_tty_line_edit(uint32_t cmd, uint32_t anchor_colrow, uint32_t cursor_off);

#endif
