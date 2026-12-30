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

#ifndef DRV_FORMAT_H
#define DRV_FORMAT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "../../include-kernel/bootinfo.h"
#include "../../include-kernel/block.h"
#include "../../userspace/include/fileattrs.h"
#include "../../userspace/include/udevices_struct.h"

#define DRV_MAGIC "DRV1"

#define DRV_RELOC_ABS32 1
#define DRV_RELOC_PC32  2

//Общий ABI драйверов файловых систем

#define FS_DRIVER_ABI_VERSION 1

#define KBD_DRIVER_NOT_READY   -2

#define DESCR_FRAMEBUFFER_DRIVER   1
#define DESCR_FILESYSTEM_DRIVER    2
#define DESCR_KEYBOARD_DRIVER      3
#define DESCR_BLOCKDEVICE_DRIVER   4
#define DESCR_USB_DRIVER           5
//Высокоуровневые слои графики/звука (kernel_graphic_layer.h / kernel_sound_layer.h)
#define DESCR_GRAPHICS_DRIVER      6
#define DESCR_SOUND_DRIVER         7
#define DESCR_MOUSE_DRIVER         8


#define BLK_REMOVABLE   0x0001
#define BLK_READONLY    0x0002
#define BLK_PARTITION   0x0004


//Порт i8042 (0x64/0x60) в рантайме принадлежит ядру (isr.c).
//Драйвер забирает AUX-байты из ядерного кольца через read_byte/drain_ptr.
//v3: get_press_stats - точный счет нажатий левой кнопки на уровне пакетов
#define MOUSE_ABI_VERSION   3

//Коды шага детекта PS/2 (попадают в mouse_driver_api_t->debug4).
//Ядро печатает расшифровку на загрузочном экране, если мышь не нашлась
#define MPST_OK          0    //детект прошел (или еще не начинался)
#define MPST_WR_TIMEOUT  1    //контроллер не принимает байт (IBF не снимается)
#define MPST_NO_CCB      2    //нет ответа на чтение CCB (0x20)
#define MPST_NO_ACK      3    //мышь не ответила ACK на Reset 0xFF — мышь не подключена
#define MPST_NO_BT       4    //после Reset нет 0xAA (самотест провалился); debug5 = что пришло
#define MPST_NO_F6       5    //нет ACK на 0xF6 (defaults)
#define MPST_NO_F3       6    //нет ACK на 0xF3 (частота) или на байт-параметр
#define MPST_NO_F4       7    //нет ACK на 0xF4 (enable reporting)

// ======================= Пользовательский ioctl-интерфейс драйверов =======================
//
//  - Ядро ведет реестр загруженных драйверов по именам ("ac97", "usb", ...);
//  - Ring 3 получает адрес драйвера одним системным вызовом SYS_DRV_OPEN
//    и дальше работает с ним через единый SYS_DRV_IOCTL (оп + указатель на аргумент)
//  - Драйвер по желанию отдаёт Ring 3 свою выделенную память через DRV_IOCTL_GET_SHARED:
//    Менеджер памяти отображает её в адресное пространство задачи, и программа получает
//    "адрес структуры для работы с драйвером", с которой дальше работает сама
//    без системных вызовов;
//  - Вызовы, которые должны отрабатывать по таймеру, остаются за ядром:
//    Драйвер заполняет timer_poll в drv_user_api_t, и ядро вызывает его из IRQ0 (PIT 100 Гц).
//    timer_poll делает короткую неблокирующую работу, никакого yield()/schedule() —
//    функция крутится в контексте прерывания.
//
//ioctl-обработчик, наоборот, выполняется в контексте вызвавшей задачи (её CR3):
//он может спать через yield_ptr, ждать устройство и т.д.

#define DRV_USER_ABI_VERSION 1

//флаги drv_user_api_t.flags / capabilities драйвера
#define DRV_UF_IOCTL    0x01   //есть ioctl-обработчик
#define DRV_UF_MMAP     0x02   //есть shared-память (DRV_IOCTL_GET_SHARED)
#define DRV_UF_TIMER    0x04   //есть timer_poll (таймерный опрос ядра)

//Общие op-коды (номера 0..255 заняты менеджером; драйверы используют
//свои op-коды с базы 0x100, см. например ac97_user.h)
#define DRV_IOCTL_GET_INFO    1  //arg = drv_info_t* (out) — карточка драйвера
#define DRV_IOCTL_GET_SHARED  2  //arg = drv_shared_map_t* — отобразить shared-память
                                 //драйвера в задачу (требует DRV_UF_MMAP)

//Ошибки менеджера драйверов (возвращаются Ring 3 через eax)
#define DRV_ERR_GENERIC     (-1)
#define DRV_ERR_NOTFOUND    (-2)   //драйвера с таким именем нет в реестре
#define DRV_ERR_BADHANDLE   (-3)   //хэндл не открыт или уже закрыт
#define DRV_ERR_NOIF        (-4)   //у драйвера нет Ring-3 интерфейса (user_api = NULL)
#define DRV_ERR_BADARG      (-5)   //плохой указатель/размер/op
#define DRV_ERR_BUSY        (-6)
#define DRV_ERR_NOMEM       (-7)
#define DRV_ERR_UNSUPPORTED (-8)
#define DRV_ERR_STATE       (-9)   //операция недопустима в текущем состоянии
#define DRV_ERR_PERM        (-10)  //ACL: задача не имеет права на этот драйвер
                                  //(не залогинена / не суперпользователь)

//флаги drv_shared_map_t.flags
#define DRV_SHARED_UC       0x01   //отобразить uncached (PCD|PWT) — для DMA-памяти

//Карточка драйвера (DRV_IOCTL_GET_INFO)
typedef struct drv_info
{
    uint32_t abi_version;       //= DRV_USER_ABI_VERSION
    char     name[24];          //имя в реестре ("ac97", "usb", ...)
    char     longname[48];      //человекочитаемое описание
    uint8_t  type;              //DESCR_* из этого файла
    uint32_t flags;             //DRV_UF_*
} drv_info_t;

//Запрос/результат DRV_IOCTL_GET_SHARED.
//Драйвер заполняет phys/size/flags, менеджер после успешного маппинга
//записывает user_va в эту же структуру (в адресном пространстве задачи).
typedef struct drv_shared_map
{
    uint32_t phys;              //[драйвер] физический адрес shared-блока
    uint32_t size;              //[драйвер] размер в байтах (кратно 4096)
    uint32_t flags;             //[драйвер] DRV_SHARED_*
    void    *user_va;           //[менеджер] -> VA в адресном пространстве задачи
} drv_shared_map_t;

typedef struct drv_user_api
{
    uint32_t version;           //= DRV_USER_ABI_VERSION
    uint32_t flags;             //DRV_UF_*
    void    *user_priv;         //контекст драйвера для callbacks ниже

    //ioctl-диспетчер:
    //выполняется в контексте задачи (её CR3), может спать/ждать.
    //uarg — указатель Ring 3 (менеджер проверяет, что он лежит в диапазоне адресного пространства
    //задачи);
    //драйвер сам проверяет размер/содержимое под свои op-коды.
    //Возврат: 0 или отрицательный код (свои ошибки или DRV_ERR_*).
    int (*ioctl)(void *user_priv, uint32_t op, void *uarg, uint32_t uarg_size);
    //Таймерный опрос ядра из IRQ0 (PIT 100 Гц).
    //Обязателен только короткий неблокирующий код:
    //Чтение регистров устройства, обновление позиций, разгон DMA — Никаких yield()/schedule()/долгих ожиданий.
    //NULL — драйвер не нуждается в таймерном опросе.
    void (*timer_poll)(void *user_priv);
} drv_user_api_t;



//Типы устройств-провайдеров в реестре драйвера мыши
#define PTYPE_PS2      1
#define PTYPE_USB_HID  2   //зарезервировано: USB-драйвер зарегистрирует HID-мышь,
                           //когда появится поддержка HID (usb_driver_api->mouse)

#define MAX_POINT_DEVICES 4


typedef struct
{
    uint8_t type;
    void *struct_ptr;
} description_driver_api_t;



typedef struct block_driver_api
{
    uint32_t version;     // = 1, для совместимости в будущем
    bool     enabled;
    //I/O
    int (*read)  (uint32_t dev_id, uint64_t lba, uint32_t count, void *buf);
    int (*write) (uint32_t dev_id, uint64_t lba, uint32_t count, const void *buf);
    //Информация об устройстве (для enum, для отладки)
    int (*get_info)(uint32_t dev_id, block_info_t *out);
    //Перечисление всех устройств
    //index = 0, 1, 2, ... ; возвращает -1 (или FS_NOT_FOUND) в конце
    int (*enum_devices)(int index, block_info_t *out);
    //Поиск по имени ("sda1", "usb0p1") — для mount-by-name из userspace
    int (*find_by_name)(const char *name, uint32_t *out_id);
    //Партиции
    int (*get_partition)(uint32_t disk_id, uint32_t part_num, uint32_t *out_id);
    int (*scan_partitions)(uint32_t disk_id);          //MBR/GPT скан, регистрация дочерних
    //Hints
    int (*resolve_boot_drive)(uint32_t bios_drive, uint32_t *out_id);
    //Возвращает id зарегистрированного устройства (0..N-1) или отрицательный FS_* при ошибке
    int (*register_device)(const char *name, uint32_t sector_count, uint32_t flags,
                           int (*read_fn)(void*, uint64_t, uint32_t, void*),
                           int (*write_fn)(void*, uint64_t, uint32_t, const void*),
                           void *priv);

    //Снять устройство с регистрации (USB-hotplug: Флешку вынули)
    //id остаётся зарезервирован за слотом; последующие read/write/get_info
    //по нему возвращают FS_IO_ERROR/FS_NOT_FOUND, или 0 при успехе
    int (*unregister_device)(uint32_t dev_id);


    //Экспортные указатели ядра для внутренних нужд драйвера
    void *(*malloc_ptr)(uint32_t size);
    void  (*free_ptr)(void *ptr);
    void  (*yield_ptr)(void);       //Указатель на yield() ядра для асинхронного сна

    //Флаг IRQ6 (isr.c) для FDC-транспорта "Дискеты"
    //NULL на старом ядре — FDC-транспорт не должен трогать дискету,
    //регистрация fd0 в этом случае не выполняется
    volatile uint8_t *floppy_irq_fired_ptr;

    //Указатель на запрет вызова schedule() из IRQ-контекста (см. fs_driver_api_t).
    //FDC-транспорт захватывает его на время команды контроллеру
    volatile uint8_t *schedule_lock_ptr;

} block_driver_api_t;




typedef struct
{
    void (*put_pixel)(int,int,uint32_t);
    void (*fill_rect)(int,int,int,int,uint32_t);
    void (*clear)(uint32_t);
    void (*draw_char)(uint32_t,uint32_t,unsigned char,uint32_t);
    void (*draw_string)(uint32_t,uint32_t,const char*,uint32_t);
    void (*draw_hex)(uint32_t,int,int);
    void (*draw_codepoint)(uint32_t x, uint32_t y, uint32_t codepoint, uint32_t color);

    void* (*malloc_ptr)(uint32_t size);
    void  (*free_ptr)(void *ptr);

    void (*set_fg)(uint32_t color);
    void (*set_bg)(uint32_t color);
    uint32_t (*get_fg)(void);
    uint32_t (*get_bg)(void);
    void (*scroll_up)(uint32_t start_y, uint32_t end_y, uint32_t line_height);

    void (*set_wallpaper)(const void *src_user_buffer, uint32_t size);
    void (*clear_tile)(int x, int y, uint32_t fallback_color);
    bool (*has_wallpaper)(void);

    int (*scroll_rect)(int x, int y, int w, int h, int dy, uint32_t fill);
    int (*blit)(int x, int y, int w, int h, const void *src);

    const uint8_t (*font)[8];
    //const void *active_locale;
    const void *(*get_active_locale_ptr)(void);
    const void *(*font_lookup_ptr)(const void *font, uint32_t cp);

} fb_driver_api_t;


typedef struct
{
    //Функция-коллбэк, вызывается ядром из обработчика IRQ1
    //Передает сырой скан-код из порта 0x60 в драйвер
    void (*irq_callback)(uint8_t scancode);

    //Функция чтения символа вызывается ядром из системного вызова SYS_READ (stdin)
    //Возвращает транслированный ASCII-символ.
    //Должна блокировать таск (через yield), если буфер пуст
    uint32_t (*get_char_blocked)(void);

    //Функция проверки наличия символов (неблокирующий опрос, аналог kbhit)
    int (*has_chars)(void);

    //Экспортные указатели ядра для внутренних нужд драйвера
    void *(*malloc_ptr)(uint32_t size);
    void  (*free_ptr)(void *ptr);
    void  (*yield_ptr)(void);       //Указатель на yield() ядра для асинхронного сна

    //uint32_t debug_val1;
} kbd_driver_api_t;



typedef struct
{
    uint32_t id;
    uint32_t size;
    uint32_t attributes;
    uint32_t private_data;
} fs_node_t;

typedef struct
{
    char name[256];
    uint32_t id;
    uint32_t size;
    uint32_t attributes;
    uint32_t inode;
    uint32_t type;
} fs_dirent_t;


typedef struct
{
    uint32_t size;
    uint32_t attributes;
    uint32_t create_time;
    uint32_t modify_time;
} fs_stat_t;

typedef struct
{
    uint32_t block_size;    //размер блока/кластера в байтах
    uint32_t total_blocks;  //всего блоков
    uint32_t free_blocks;   //свободных блоков
    uint32_t total_inodes;  //всего inode (0 если не применимо)
    uint32_t free_inodes;   //свободных inode (0 если не применимо)
} fs_statfs_t;

//Unix-права доступа к файлу (Unix DAC, см. vfs_check_perm).
//Драйвер ФС, хранящий права (ext2: i_uid/i_gid/i_mode), реализует get_perm в fs_driver_api_t.
//ФС без прав (FAT12) оставляет get_perm == NULL -
//VFS считает такой том открытым для всех (политика "всё root:root 0777").
typedef struct
{
    uint32_t uid;    //владелец
    uint32_t gid;    //группа
    uint32_t mode;   //unix-режим: Тип файла (0x8000/0x4000) + rwxrwxrwx
} fs_perm_t;

//Креды активной задачи.
//Ядро отдаёт их ФС-драйверу через fs_driver_api_t .get_current_cred -
//драйвер использует их как владельца создаваемых файлов/каталогов (ext2_touch/ext2_mkdir).
typedef struct
{
    uint32_t uid;    //uid задачи (FS_UID_NOBODY = не залогинен)
    uint32_t gid;    //основная группа
    uint32_t su;     //1 = член группы superuser: ядро само учитывает это
                     //при проверках прав, драйверу нужно только для владельца
} fs_cred_t;

//uid задачи, еще не прошедшей вход в систему (login).
//Владельцем файлов, созданных до входа, остается системный 0
#define FS_UID_NOBODY 0xFFFFu

//SYS_CHOWN: Значение "поле не менять" для uid/gid
//(0xFFFF занят FS_UID_NOBODY, а валидные uid/gid в ext2 - 16-битные)
#define FS_CHOWN_KEEP 0xFFFFFFFFu

typedef struct
{
    int (*mount)(uint32_t drive);
    int (*unmount)(void *volume);
    int (*lookup)(void *vol,const char *name,void *out,uint32_t *out_entry_id);
    int (*open)(void *vol,const char *path,uint32_t flags);
    int (*touch)(void *vol, const char *path);
    int (*close)(int fd);
    int (*read)(int fd,void *buffer,uint32_t size);
    int (*write)(int fd,const void *buffer,uint32_t size);
    int (*unlink)(void *vol, const char *path);
    int (*seek)(int fd,uint32_t position);
    int (*tell)(int fd);
    int (*readdir)(int dir,fs_dirent_t *entry);
    int (*mkdir)(void *vol, const char *path);
    int (*rmdir)(void *vol, const char *path);
    int (*stat)(void *vol,const char *path,fs_stat_t *st);
    int (*rename)(void *vol, const char *oldpath, const char *newpath);
    void *(*get_volume)(uint32_t id);

    volatile uint8_t *floppy_irq_fired_ptr;  //irq6 flag
    //void *dma_buffer;

    void (*relink_drive_id)(uint32_t index, uint32_t id);

    void *(*malloc_ptr)(uint32_t size);
    void  (*free_ptr)(void *ptr);

    //Указатель на запрет вызова shedule() из обработчика прерываний - нужно для
    //долгих операций с диском, чтобы по прерыванию 32 не вылетело и не испортило стек
    volatile uint8_t *schedule_lock_ptr;
    //Владение kernel_schedule_lock (см. isr.c / systemcall_spawn_process)
    //Драйвер не должен безусловно писать 1/0 в чужой флаг:
    //systemcall_spawn_process держит блокировку всё время спавна (защита CR3-окон).
    //Обнуление её из драйвера открывает окно вытеснения внутри спавна -> Page Fault в чужом адресном пространстве.
    //Драйвер становится владельцем только если флаг был 0 и снимает его только если
    //владелец — он сам.
    //we = KSL_ACQUIRE(p); ...операция...; KSL_RELEASE(p, we);
#define KSL_ACQUIRE(p) __extension__ ({ volatile uint8_t *_ksl_p = (p); \
            uint8_t _ksl_we = 0; \
            if (_ksl_p && *_ksl_p == 0) { *_ksl_p = 1; _ksl_we = 1; } \
            _ksl_we; })
#define KSL_RELEASE(p, we) do { volatile uint8_t *_ksl_p = (p); \
            if (_ksl_p && (we)) *_ksl_p = 0; } while (0)

    //Доступен ли block device interface в драйвере
    bool block_device_driver_enabled;
    const struct block_driver_api *block;   //NULL пока блочный драйвер не загружен

    //uint32_t debug1;
    uint32_t __ext2_dbg_hit_lba;

    const char *fs_name;                              //"ext2", "fat12"
    int (*statfs)(void *vol, fs_statfs_t *statfs); //NULL если не поддерживается

    //Unix DAC: Права пути (uid/gid/mode).
    //Пути — относительно точки монтирования, в тех же координатах, что open/stat/mkdir.
    //Пустой путь или "/" — корень тома.
    //NULL = ФС не хранит права (FAT12) - VFS пропускает все проверки на этом томе
    int (*get_perm)(void *vol, const char *path, fs_perm_t *out);

    //Unix DAC: Смена прав/владельца пути (SYS_CHMOD/SYS_CHOWN).
    //Пути - в тех же координатах, что get_perm/open/mkdir.
    //chmod: mode — только rwx-биты (0..0777), тип файла (0xF000) сохраняет драйвер.
    //chown: uid/gid = FS_CHOWN_KEEP — поле не менять.
    //NULL (как у FAT12) = том без прав - VFS вернет VFS_STATUS_NOT_SUPPORTED
    int (*chmod)(void *vol, const char *path, uint32_t mode);
    int (*chown)(void *vol, const char *path, uint32_t uid, uint32_t gid);

    //Креды активной задачи (fs_cred_t*) для установки владельца создаваемых файлов.
    //Пришивается ядром в use_drivers.c; может быть NULL до инициализации задач
    const fs_cred_t *(*get_current_cred)(void);

} fs_driver_api_t;


typedef struct
{
    //Оставлено для работы в USB-legacy, первое найденное устройство
    uint32_t vid;
    uint32_t pid;
    uint32_t dev_class;
    uint32_t sector_count;
    uint32_t sector_size;
    uint32_t block_id;
    uint32_t port;

    //Полный список найденных устройств:
    //Драйвер заполняет, ядро читает после usb_start() и кладёт каждую запись в usb_registry
    uint32_t device_count;
    usb_dev_record_t devices[USB_REGISTRY_MAX];

    uint32_t last_error;

    volatile uint8_t *schedule_lock_ptr;

    const struct block_driver_api *block; //ссылка на структуру блочного драйвера


    int (*usb_start)(void);

    //Ручной hotplug-rescan (SYS_USB_RESCAN):
    //пересмотреть порты уже инициализированных контроллеров, добавить появившиеся
    //устройства, снять исчезнувшие (включая разрегистрацию block-устройств)
    //и пересобрать devices[]
    //Возвращает число устройств после обновления или отрицательный код
    //Если контроллеры ещё не инициализированы — выполняет полный usb_start
    int (*usb_update)(void);


    uint32_t debug1;
    uint32_t debug2;
    uint32_t debug3;
    uint32_t debug4;
    uint32_t debug5;
    uint32_t debug6;
    uint32_t debug7;
    uint32_t debug8;
    uint32_t debug9;

    void (*vmm_map_pages_ptr)(uint32_t phys, uint32_t size);
    void (*vmm_map_pages_uncached_ptr)(uint32_t phys, uint32_t size);
    //DMA-совместимая память - физически непрерывные страницы
    //Возвращает виртуальный адрес (для доступа из драйвера) и записывает физический в *phys_out
    //(для TD/QH/буферов, куда контроллер обращается по физическому адресу)
    //На x86 identity-mapped регион: virt == phys, но драйвер не должен на это полагаться — только через этот API
    void *(*dma_alloc_ptr)(uint32_t size, uint32_t *phys_out);
    void  (*dma_free_ptr)(void *virt, uint32_t size);

    //Экспортные указатели ядра для внутренних нужд драйвера
    void *(*malloc_ptr)(uint32_t size);
    void  (*free_ptr)(void *ptr);
    void  (*yield_ptr)(void);       //Указатель на yield() ядра для асинхронного сна

    uint32_t (*get_ticks)(void);

    void (*load_screen_add_string)(const char *fmt, ...);
    void (*fake_load_screen_add_string)(const char *fmt, ...);


} usb_stack_driver_api_t;


typedef struct
{
    uint8_t scancode; //Физический скан-код клавиши (1..127)
    uint8_t type;     //1 - Нажата (Press), 0 - Отпущена (Release)
} kbd_event_t;




// ======================= Mouse driver ABI =======================

//Дельта одного устройства-провайдера за один опрос
//dx, dy — в экранных координатах (dy>0 — движение вниз по экрану)
//Каждый провайдер сам приводит знак к этой конвенции (PS/2 инвертирует)
typedef struct{
    int16_t dx;
    int16_t dy;
    int16_t wheel;
    uint8_t buttons;   //bit0=L, bit1=R, bit2=M
} mouse_delta_t;

//Состояние единого курсора (модель Windows:
//Все подключённые устройства двигают один курсор — их дельты суммируются,
//кнопки объединяются по OR)
typedef struct{
    int16_t x, y;      //текущая позиция курсора
    int16_t dx, dy;    //дельта, накопленная с предыдущего вызова poll()
    uint8_t buttons;
    uint8_t device_count;
    //Точный учет нажатий левой кнопки (ABI v3, расширение полей в хвосте
    //структуры - старые клиенты, читающие только начало, совместимы).
    //Отдается клиентам SYS_MOUSE_GET/POLL: клик, целиком легший между
    //опросами приложения (фолбэк chorus без разделяемой страницы мыши),
    //не теряется. press_seq - накопительный счетчик переходов bit0 0->1
    //на уровне пакетов (никогда не сбрасывается), press_x/y - позиция
    //курсора в момент последнего нажатия
    uint32_t press_seq;
    int16_t  press_x;
    int16_t  press_y;
} mouse_state_t;

//Запись реестра провайдеров внутри драйвера мыши
typedef struct{
    char name[16];
    uint8_t type;
    uint8_t priority;
    uint8_t used;
    int (*poll_fn)(void *priv, mouse_delta_t *out);
    void *priv;
} mouse_dev_entry_t;

//Информация об устройстве (для get_device_info / lsdev)
typedef struct{
    char name[16];
    uint8_t type;      //PTYPE_*
    uint8_t buttons;
    uint8_t used;
} mouse_info_t;

//API, которое mouse.drv отдает ядру через description_driver_api_t
typedef struct{
    uint32_t version;  //= MOUSE_ABI_VERSION
    uint8_t  enabled;  //1 — хотя бы одно устройство найдено и инициализировано

    //Единый опрос:
    //Суммирует дельты всех провайдеров, двигает курсор,
    //возвращает итоговое состояние (позиция + дельта с прошлого вызова)
    int (*poll)(mouse_state_t *out);
    int (*set_pos)(int16_t x, int16_t y);
    int (*get_device_info)(int idx, mouse_info_t *out);

    //Регистрация внешних провайдеров (место для будущего USB-HID):
    //usb_driver_api->mouse->register_device("usbhid0", PTYPE_USB_HID, 5, usb_mouse_poll_fn, ctx);
    int (*register_device)(const char *name, uint8_t type, uint8_t priority,
                           int (*poll_fn)(void*, mouse_delta_t*), void *priv);
    int (*unregister_device)(int idx);

    //Экспортные указатели ядра для внутренних нужд драйвера
    void *(*malloc_ptr)(uint32_t size);
    void  (*free_ptr)(void *ptr);
    void  (*yield_ptr)(void);

    //Кольцо AUX-байтов в ядре (заполняется обработчиками IRQ1/IRQ12 в isr.c).
    //read_byte: 0 — байт в *out, -1 — кольцо пусто.
    int (*read_byte)(uint8_t *out);
    //Разложить байты, застрявшие в выходном буфере i8042.
    //Страховка на случай, когда IRQ12 не срабатывает (бит1 CCB не встал):
    //ядро вычитывает буфер, клавиатурные байты отдает клавиатуре, мышиные возвращает в кольцо.
    //0 — страховка недоступна, poll просто живет по IRQ
    void (*drain_ptr)(void);

    volatile uint8_t *irq_fired_ptr;   //флаг IRQ12 из isr.c (пришивается ядром)

    uint32_t debug1;   //сколько устройств в реестре после загрузки
    uint32_t debug2;   //принято PS/2-пакетов
    uint32_t debug3;   //resync-событий (потеря границы пакета)
    //Диагностика детекта:
    //debug4 — шаг, на котором мышь не нашлась (MPST_*),
    //debug5 — последний принятый байт на этом шаге (0xFFFFFFFF, если тишина),
    //debug6 — биты: bit0 = контроллер ответил на чтение CCB (0x20),
    //bit1 = провайдер зарегистрирован по fallback-детекту (без handshake)
    uint32_t debug4;
    uint32_t debug5;
    uint32_t debug6;

    //ABI v3: Точный учет нажатий левой кнопки на уровне пакетов провайдера.
    //NULL или version < 3 - ядро остается на тиковом сэмплинге кнопок
    int (*get_press_stats)(uint32_t *total, int16_t *px, int16_t *py);
} mouse_driver_api_t;




#endif
