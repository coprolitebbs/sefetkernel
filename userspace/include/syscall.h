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

#ifndef SYSCALL_H
#define SYSCALL_H

#define SYS_FILL_SCREEN     2
#define SYS_EXIT                    3
#define SYS_YIELD                   4
#define SYS_DRAW_STRING     5
#define SYS_DRAW_CHAR       6
#define SYS_GET_FB_INFO     7
#define SYS_ALLOC_PAGE      8
#define SYS_FREE_PAGE       9

#define SYS_OPEN           10
#define SYS_READDIR        11
#define SYS_CLOSE          12
#define SYS_READ           13
#define SYS_WRITE          14
#define SYS_MKDIR          15
#define SYS_UNLINK         16
#define SYS_RMDIR          17
#define SYS_STAT           18
#define SYS_SEEK           19
#define SYS_RENAME         20

//#define SYS_DRAW_CHAR      21

#define SYS_SPAWN          31
#define SYS_WAIT_PID       32
#define SYS_GET_MEM_INFO   33
#define SYS_SET_WALLPAPER  34
#define SYS_SBRK           35

#define SYS_CHDIR          41
#define SYS_GETCWD         42
#define SYS_TELL           43
#define SYS_GET_BOOTINFO   44
#define SYS_KBD_HIT        45
#define SYS_CLEAR_TILE     46

#define SYS_GET_TICKS      47
#define SYS_DUP2           48
#define SYS_ISATTY         49
#define SYS_KBD_SET_MODE   50

#define SYS_TTY_GET_FLAGS         51
#define SYS_TTY_SET_FLAGS         52
#define SYS_LOCALE_GET            53
#define SYS_LOCALE_GET_KEYMAP     54
#define SYS_GET_CONSOLE_GEOMETRY  55
#define SYS_SCROLL_RECT           56
#define SYS_FB_BLIT               57
#define SYS_CLEAR_SCREEN          58
#define SYS_CLIPBOARD             59

//реестр USB устройств
#define SYS_USB_COUNT             60   //-> eax = число устройств
#define SYS_USB_GET_DEV           61   //ebx = idx, ecx = usb_dev_info_t*
#define SYS_GET_CURSOR_POS        62

#define SYS_GET_MOUNT_COUNT       63
#define SYS_GET_MOUNT_INFO        64

//Управление курсором редактора строки из Ring-3 (см. systemcall_tty_line_edit)
#define SYS_TTY_LINE_EDIT         65

//Графическая подсистема:
//Карточка активного видеодрайвера, его текущий режим, fix-информация и список доступных
//разрешений (источник — реестр graphic_layer.c:
//fbdrv-fallback или загруженный vesa_fb и т.п.)
#define SYS_GRAPH_INFO            66

//реестр PCI устройств
#define SYS_PCI_COUNT             67   //-> eax = число устройств (ленивое сканирование шин)
#define SYS_PCI_GET_DEV           68   //ebx = idx, ecx = pci_dev_record_t*
#define SYS_PCI_READ_CFG          69   //ebx = PCI_BDF(bus,dev,func), ecx = offset; -> eax = dword или -1

//Ручной USB-hotplug:
//Пересмотреть порты активных USB-контроллеров (вставлено/вынуто),
//перестроить реестр устройств и блок-слой.
//eax = число устройств после обновления или отрицательный код ошибки
#define SYS_USB_RESCAN            70

//Примитивы графического слоя из Ring-3: заливка/линия/копирование/блит.
//eax = SYS_GR_PRIM, ebx = op (GR_PRIM_*), ecx = указатель задачи на массив int32[6] с
//параметрами операции (раскладка по операциям).
//Возврат — код GR_ERR_* ядра (0 = успех).
//Примитивы идут через активный драйвер графического слоя:
//На Geode это аппаратные fill/copy/вектор GP, на остальных — программные реализации поверх LFB
#define SYS_GR_PRIM               71

//Мышь
#define SYS_MOUSE_GET             72
#define SYS_MOUSE_POLL            73
#define SYS_MOUSE_SET_POS         74

//Драйверный ioctl-интерфейс (менеджер drv_user.c):
//Реестр именованных драйверов и три универсальных вызова.
//ABI в drv_format.h (drv_user_api_t), пользовательские обертки в userspace/lib/udrv.c.
#define SYS_DRV_OPEN              75  //ebx = const char *name -> eax = handle
#define SYS_DRV_IOCTL             76  //ebx = handle, ecx = op, edx = void *uarg,
                                      //esi = uarg_size -> eax = код драйвера
#define SYS_DRV_CLOSE             77  //ebx = handle

//=== Вход в систему и креды (Unix DAC) ===
//SYS_LOGIN:
//Завершить вход на текущем терминале. ebx = uid, ecx = gid, edx = флаг su (член группы superuser).
//Разрешён только задачам с uid = UID_NOBODY (0xFFFF):
//Успех: eax = 0, креды записаны в задачу и в сессию текущего терминала
//(по сессии kernel_init_thread продолжает загрузку: shell + autostart)
#define SYS_LOGIN                 78
#define SYS_GETUID                79  //-> eax = uid текущей задачи
#define SYS_GETGID                80  //-> eax = gid текущей задачи
#define UID_NOBODY                0xFFFFu

//SYS_CHUSER:
//Смена пользователя текущей задачи (команда chuser внутри shell).
//ebx = const char *name, ecx = const char *pass — указатели Ring 3 на строки.
//Аутентификация выполняется в ядре (users.cfg + groups.cfg + SHA-256, ksha256.c)
//Разрешён только залогиненной задаче (uid != UID_NOBODY):
//Начальный вход - исключительно через login/SYS_LOGIN.
//При успехе (eax = 0) креды меняются у вызвавшей задачи и в сессии текущего терминала.
//Дети наследуют новые креды.
//Отказ (eax < 0): Неверное имя/пароль, пользователь не найден, не залогинен.
#define SYS_CHUSER                81
#define SYS_GETSU                 82  //-> eax = флаг su текущей задачи (суперпользователь)

//Зарезервировано под оконную подсистему:
//83 = SYS_WM_IOCTL (op-протокол оконного менеджера, по образцу SYS_DRV_IOCTL)
//84 = SYS_PROC (список процессов, kill, killtree)

//SYS_GET_TTY_ID:
//-> eax = номер управляющего терминала текущей задачи (индекс в tty_terminals).
//0 = системная консоль (дискетный режим: login, kprintf, Сехмет на весь экран).
//1..TTY_TERMINALS_COUNT-1 = терминалы окон оконного менеджера (наследуются при spawn).
//Потребитель - Сехмет:
//wallpaper ставит только хозяин tty 0 (на дискетке - сам Сехмет, в ext2-сборке - оконный менеджер),
//инстансы Сехмет в окнах обои не трогают
#define SYS_GET_TTY_ID            85

//=== Учётная запись и права (Unix DAC) ===
//SYS_GETUSER:
//ebx = char *user_buf, ecx = размер буфера (имя + терминатор).
//-> eax = длина имени текущего пользователя, -1 = имени нет.
//Ядро резолвит uid задачи по /config/boot/users.cfg (секции {user:имя}).
//Для задач без сессии (UID_NOBODY) и uid вне users.cfg (загрузка без входа,
//например дискетка) вернётся -1 - вызывающий подставляет "unknown".
//Буфер всегда терминируется нулём
#define SYS_GETUSER               86

//SYS_CHMOD:
//ebx = const char *path, ecx = mode (только rwx-биты 0..0777).
//Тип файла (старшие биты 0xF000) сохраняет драйвер ФС.
//Unix DAC: Менять права может владелец объекта и su (потоки ядра - как su).
//Тома без прав (FAT12) -> -8 (NOT_SUPPORTED)
#define SYS_CHMOD                 87

//SYS_CHOWN:
//ebx = const char *path, ecx = uid, edx = gid; CHOWN_KEEP = поле не менять.
//Смена владельца/группы - только su (аналог root в Linux).
//ext2 хранит 16-битные uid/gid: Значения выше 0xFFFF отвергаются
#define SYS_CHOWN                 88

#define CHOWN_KEEP                0xFFFFFFFFu

//=== SYS_WM_IOCTL (83): op-протокол оконного менеджера (Ring 3) ===
//eax = SYS_WM_IOCTL, ebx = op, ecx = void *uarg (Ring 3), edx = uarg_size
//-> eax = WM_OK (0) или WM_ERR_* (отрицательные)
//Все операции, кроме REGISTER, разрешены только зарегистрированному WM
//(владельцу реестра); uarg проверяется как в SYS_DRV_IOCTL (диапазон + маппинг страниц)
#define SYS_WM_IOCTL             83


//=== SYS_PROC (84): управление процессами с политикой Unix DAC ===
//eax = SYS_PROC, ebx = op, ecx = void *uarg (Ring 3), edx = uarg_size
//-> eax = WM_OK или WM_ERR_*
//Политика: su видит и может убить все процессы, включая ядерные задачи;
//обычный юзер видит и убивает только свои (uid совпадает, не TASK_DRIVER);
//задачи с uid = UID_NOBODY никого не видят. idle (pid 0) не убивается никогда
#define SYS_PROC                 84

//оп-коды SYS_PROC (ebx):
#define PROC_OP_LIST      1     //uarg = proc_list_arg_t -> заполнить entries, eax = WM_OK
#define PROC_OP_INFO      2     //uarg = wm_proc_info_t (in: pid; out: остальное)
#define PROC_OP_KILL      3     //uarg = proc_pid_arg_t -> убить процесс
#define PROC_OP_KILLTREE  4     //uarg = proc_pid_arg_t -> убить процесс и всех потомков по ppid
                                 //(ядерные задачи pid 0/TASK_DRIVER в дереве пропускаются)

//Запись о процессе (PROC_OP_LIST/PROC_OP_INFO)
typedef struct
{
    uint32_t pid;
    uint32_t ppid;
    uint32_t uid;
    uint32_t gid;
    uint32_t su;
    uint32_t tty_id;
    uint32_t state;              //TASK_* из ядра (0=RUNNING, 1=READY, 2=BLOCKED, 3=TERMINATED)
    char     name[16];           //basename образа / первый токен cmdline
} wm_proc_info_t;

typedef struct
{
    uint32_t max_entries;        //размер буфера Ring 3
    uint32_t written;            //out: сколько записано
    wm_proc_info_t *entries;     //Ring 3 буфер
} proc_list_arg_t;

typedef struct
{
    uint32_t pid;
} proc_pid_arg_t;

//оп-коды SYS_GR_PRIM (ebx) и раскладка int32[6] (ecx -> params[]):
#define GR_PRIM_FILL_RECT   1   //params: x, y, w, h, color(0x00RRGGBB)
#define GR_PRIM_DRAW_LINE   2   //params: x0, y0, x1, y1, color(0x00RRGGBB)
#define GR_PRIM_COPY_AREA   3   //params: sx, sy, w, h, dx, dy
#define GR_PRIM_BLIT        4   //params: x, y, w, h, (int32)указатель на буфер
//Буфер: пиксели формата текущего режима, без padding: строка = w*(bpp/8) байт, h строк

//оп-коды для SYS_GRAPH_INFO (ebx = op)
#define GRAPH_INFO_DRIVER   0   //ecx = u_gr_driver_info_t*
#define GRAPH_INFO_MODE     1   //ecx = индекс режима, edx = u_gr_mode_info_t*
#define GRAPH_INFO_CURRENT  2   //ecx = u_gr_mode_info_t* — текущий режим
#define GRAPH_INFO_FIX      3   //ecx = u_gr_fix_info_t* — fix-информация
#define GRAPH_INFO_SET_MODE 4   //ecx = индекс режима; возврат 0 или код GR_ERR_*

#define SYS_HALT_OS               99

//--- SYS_COM_DEBUG (100): отладочная строка в COM-порт ---
//ebx = указатель Ring 3 на строку (0 в конце, максимум 160 байт).
//Пишется в COM как есть (comdebug).
//Независим от ФС и прав: канал диагностики, когда файловый лог недоступен (нет файла/нет прав).
//Возврат: eax = число записанных байт или -1 (плохой указатель)
#define SYS_COM_DEBUG               100

#define KBD_DRIVER_NOT_READY   -2
#define PROCESS_IS_ACTIVE      -2


#define TTY_ECHO       0x0001
#define TTY_ICANON     0x0002
#define TTY_ISIG       0x0004
#define TTY_KBD_RAW    0x0008


#define TTY_DEFAULT    (TTY_ECHO)

//оп-коды для SYS_CLIPBOARD (ebx = op, ecx = buf, edx = size)
#define CLIP_OP_GET_SIZE   0   //ecx=edx=0 ; -> eax = размер буфера обмена
#define CLIP_OP_GET        1   //ecx=buf, edx=max; -> eax = скопировано, буфер обрезан
#define CLIP_OP_SET        2   //ecx=buf, edx=size; -> eax = 0
#define CLIP_OP_CLEAR      3   // -> eax = 0


#endif

