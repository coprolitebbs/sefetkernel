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

#include "include-kernel/use_drivers.h"
#include "include-kernel/bootinfo.h"
#include "include-kernel/driver_elf.h"
#include "include-kernel/draw.h"
#include "include-kernel/debug.h"
#include "include-kernel/isr.h"
#include "include-kernel/lib.h"
#include "include-kernel/vmm.h"
#include "include-kernel/pmm.h"
#include "include-kernel/task.h"
#include "include-kernel/kernel_heap.h"
#include "include-kernel/kconsole.h"
#include "drivers/include_drivers/drv_format.h"
#include "include-kernel/config.h"
#include "drivers/include_drivers/driver_graphic_layer.h"
#include "drivers/include_drivers/driver_sound_layer.h"
#include "include-kernel/graphic_layer.h"
#include "include-kernel/sound_layer.h"
#include "include-kernel/kconsole.h"
#include "include-kernel/wm_user.h"
#include "include-kernel/font_data.h"
#include "include-kernel/locale.h"
#include "include-kernel/font.h"
#include "include-kernel/kload_screen.h"
#include "include-kernel/usb_registry.h"
#include "include-kernel/ports_io.h"
#include "include-kernel/drv_user.h"
#include "include-kernel/comdebug.h"
#include "include-kernel/vfs.h"

//указатель на api драйвера framebuffer
fb_driver_api_t *fb = 0;

fs_driver_api_t *main_filesystem_fs_api = 0;

fs_driver_t fs_apis[FILESYSTEMS_API_MAX];

kbd_driver_api_t *kbd_driver_api = 0;

block_driver_api_t *blockdevice_driver = 0;

usb_stack_driver_api_t *usb_driver_api = 0;

mouse_driver_api_t *mouse_driver_api = 0;

//char* additional_drivers_list = "kbdps2.drv";
//обертка для получения локали
static const void *kernel_get_active_locale(void)
{
    return (const void *)locale_get_active();
}


//Универсальный USB DMA-аллокатор.
//Возвращает физически непрерывный блок, замапленный в адресное пространство ядра
//(и в адресное пространство драйвера, который живёт в том же CR3).
//Используется драйвером для QH/TD и больших transfer-буферов.
//Прототип вынесен в use_drivers.h:
//через sound_layer его же получат звуковые драйверы под DMA-кольца (AC'97, SB16)
void *kernel_usb_dma_alloc(uint32_t size, uint32_t *phys_out)
{
    if (size == 0 || !phys_out) return NULL;
    uint32_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t phys  = (uint32_t)pmm_alloc_pages(pages);
    if (!phys) return NULL;

    //Для реального железа (CF-18), HC читает/пишет память DMA в обход кэша CPU.
    //Identity-map RAM кэшируемый, поэтому перепривязываем выделенные страницы как uncached (PCD|PWT). На QEMU (TCG) это безвредно.
    vmm_map_pages_uncached(phys, pages * PAGE_SIZE);

    //Кэш процессора чистим, иначе бывают случаи вычитки мусора оттуда вместо нужных данных
    __asm__ __volatile__("wbinvd" ::: "memory");

    *phys_out = phys;
    return (void*)phys;
}

void kernel_usb_dma_free(void *virt, uint32_t size)
{
    if (!virt || size == 0) return;
    uint32_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    pmm_free_pages(virt, pages);
}


//Тики ядра для драйверов: PIT-счётчик, 100 Гц. Просто читаем глобал
static uint32_t kernel_get_ticks(void)
{
    return tick_count;
}



void drivers_init(void)
{
    module_info_t *m = 0;

    //Реестр драйверов для Ring 3 (SYS_DRV_OPEN/IOCTL/CLOSE).
    //Драйверы регистрируются по мере загрузки ниже;
    //без Ring 3 интерфейса - с user_api = NULL (видны через DRV_IOCTL_GET_INFO, ioctl -> DRV_ERR_NOIF)
    drv_user_init();
    //Реестр оконного менеджера (SYS_WM_IOCTL/SYS_PROC, wm_user.c)
    wm_user_init();

    m = &boot_info->modules[0];

    description_driver_api_t *fb_descr = (description_driver_api_t *)load_driver_elf_mem(m->start,m->size,boot_info);
    if(fb_descr && fb_descr->type == DESCR_FRAMEBUFFER_DRIVER)
        fb = (fb_driver_api_t *)fb_descr->struct_ptr;
    //(fb_driver_api_t *)load_driver_elf_mem(m->start,m->size,boot_info);

    if(!fb)
    {
        char *err = "FB Driver load error";
        draw_string(10, 20, err);
        for(;;);
    }

    fb->malloc_ptr = kmalloc;
    fb->free_ptr = kfree;
    fb->font = (const uint8_t (*)[8])font_data;
    //fb->active_locale = locale_get_active();
    fb->get_active_locale_ptr = kernel_get_active_locale;
    fb->font_lookup_ptr = (const void *(*)(const void *, uint32_t))font_lookup;


    m = &boot_info->modules[1];
    fb_descr = (description_driver_api_t *)load_driver_elf_mem(m->start,m->size,boot_info);
    if(fb_descr && fb_descr->type == DESCR_BLOCKDEVICE_DRIVER)
        blockdevice_driver = (block_driver_api_t *)fb_descr->struct_ptr;
    if(!blockdevice_driver)
    {
        char *err = "Blockdevice Driver load error";
        draw_string(10, 30, err);
        for(;;);
    }
    else
    {
        blockdevice_driver->malloc_ptr = kmalloc;
        blockdevice_driver->free_ptr   = kfree;
        blockdevice_driver->yield_ptr  = sys_yield;
        //Ядровые указатели для FDC-транспорта "Дискеты" (fd0/fd1):
        //флаг IRQ6 из isr.c и запрет schedule() на время команды FDC
        blockdevice_driver->floppy_irq_fired_ptr = &floppy_irq_fired;
        blockdevice_driver->schedule_lock_ptr    = &kernel_schedule_lock;
        if (!blockdevice_driver->enabled)
        {
            //kprintf("Block driver: no ATA devices found, keeping legacy ATA path\n");
            //blockdevice_driver->enabled = false;
            //main_filesystem_fs_api->block_device_driver_enabled = false;
        }
        block_info_t bi;
        int gi = blockdevice_driver->get_info(0, &bi);
        if (gi != FS_OK)
        {
            blockdevice_driver->enabled = false;
            //main_filesystem_fs_api->block_device_driver_enabled = false;
        }
        uint32_t real_id = 0;
        if (blockdevice_driver->resolve_boot_drive(boot_info->boot_drive, &real_id) == FS_OK && real_id == 0)
        {
            //Ничего не меняем: vfs mount 0 уже указывает на device 0
        }
        else if (real_id != 0)
        {
            //kprintf("WARN: boot drive maps to block id %d, root ext2 was mounted from ATA master - keeping legacy path to avoid remount\n", real_id);
            // Не вызываем relink; ext2 продолжит читать через legacy ATA
            // (или реализовать полноценный remount через vfs_unmount/vfs_mount)
            //main_filesystem_fs_api->relink_drive_id(0,real_id);
            //+ любые другие смонтированные тома по индексам
        }

        //main_filesystem_fs_api->block = blockdevice_driver;
        //Драйвер доступен Ring 3 под именем "block" (без ioctl-операций пока).

        //ACL DRV_ACL_SU: Прямой блочный доступ мимо проверок прав VFS -
        //разрешаем только суперпользователю
        drv_user_register("block", DESCR_BLOCKDEVICE_DRIVER, DRV_ACL_SU, 0);
    }
    //load_screen_add_string("Try to load usb");
    //USB driver
    m = &boot_info->modules[2];
    fb_descr = (description_driver_api_t *)load_driver_elf_mem(m->start,m->size,boot_info);
    if(fb_descr && fb_descr->type == DESCR_USB_DRIVER)
        usb_driver_api = (usb_stack_driver_api_t *)fb_descr->struct_ptr;
    if(usb_driver_api)
    {
        usb_driver_api->schedule_lock_ptr = &kernel_schedule_lock;
        usb_driver_api->block = blockdevice_driver;
        usb_driver_api->vmm_map_pages_ptr = vmm_map_pages;
        usb_driver_api->vmm_map_pages_uncached_ptr = vmm_map_pages_uncached;
        usb_driver_api->malloc_ptr = kmalloc;
        usb_driver_api->free_ptr   = kfree;
        usb_driver_api->yield_ptr = sys_yield;
        //usb_driver_api->debug7 = 0;
        //usb_driver_api->debug8 = 0;
        //usb_driver_api->debug9 = 0;
        usb_driver_api->load_screen_add_string = load_screen_add_string;
        usb_driver_api->fake_load_screen_add_string = fake_load_screen_add_string;
        usb_driver_api->dma_alloc_ptr = kernel_usb_dma_alloc;
        usb_driver_api->dma_free_ptr = kernel_usb_dma_free;
        usb_driver_api->get_ticks = kernel_get_ticks;

        //load_screen_add_string("USBDMA: alloc=uncached+wbinvd (kernel build 3)");

        //load_screen_add_string("clearing registry");
        usb_registry_clear();

        //load_screen_add_string("Starting usb");
        int res = usb_driver_api->usb_start();
        (void)res;

        //Драйвер сам заполнит devices[] и device_count.
        //Ядро просто перекладывает записи в реестр
        for (uint32_t i = 0; i < usb_driver_api->device_count; i++)
        {
            usb_registry_add(&usb_driver_api->devices[i]);
        }


        load_screen_add_string("USB dev: VID=%x PID=%x class=%x",usb_driver_api->vid, usb_driver_api->pid,usb_driver_api->dev_class);
        load_screen_add_string("USB: %d device(s) enumerated",usb_driver_api->device_count);

        //USB-стек доступен Ring 3 под именем "usb" (hotplug-rescan через
        //SYS_USB_RESCAN пока остается отдельным вызовом).
        //ACL DRV_ACL_SU: USB-DMA читает/пишет произвольную физическую память,
        //рядовому пользователю тут делать нечего
        drv_user_register("usb", DESCR_USB_DRIVER, DRV_ACL_SU, 0);
        /*load_screen_add_string("USB p0 step=%d res=%x vp=%x dc=%x",
            (int)usb_driver_api->debug1, usb_driver_api->debug2,
            usb_driver_api->debug5, usb_driver_api->debug6);
        load_screen_add_string("USB p1 step=%d res=%x vp=%x dc=%x",
            (int)usb_driver_api->debug3, usb_driver_api->debug4,
            usb_driver_api->debug7, usb_driver_api->debug8);
        */

    }
    else
    {
        load_screen_add_string("USB driver load error");
        //for(;;);
    }

    //load_screen_add_string("Try to load fat12");
    m = &boot_info->modules[3];
    fb_descr = (description_driver_api_t *)load_driver_elf_mem(m->start,m->size,boot_info);
    if(fb_descr && fb_descr->type == DESCR_FILESYSTEM_DRIVER)
    {
        //fs_apis[0].api = (fs_driver_api_t *)load_driver_elf_mem(m->start,m->size,boot_info);
        fs_apis[0].api = (fs_driver_api_t *)fb_descr->struct_ptr;
        fs_apis[0].type = FS_FAT12;
        fs_apis[0].api->floppy_irq_fired_ptr = &floppy_irq_fired;
        fs_apis[0].api->schedule_lock_ptr = &kernel_schedule_lock;
        fs_apis[0].api->malloc_ptr = kmalloc;
        fs_apis[0].api->free_ptr   = kfree;
        //Unix DAC: Креды активной задачи для установки владельца новых файлов
        fs_apis[0].api->get_current_cred = vfs_get_current_cred;
        if(blockdevice_driver && blockdevice_driver->enabled )
        {
            fs_apis[0].api->block = blockdevice_driver;
            fs_apis[0].api->block_device_driver_enabled = true;
        }
        else
        {
            fs_apis[0].api->block_device_driver_enabled = false;
        }
        //ACL DRV_ACL_SU: ioctl в ФС-драйвер работает мимо проверок прав VFS
        drv_user_register(fs_apis[0].api->fs_name ? fs_apis[0].api->fs_name : "fat12",
                          DESCR_FILESYSTEM_DRIVER, DRV_ACL_SU, 0);

        //fs_apis[0].api->printf_ptr = kprintf;
        if(!fs_apis[0].api)
        {
            //char *err = "FAT12 drv load error";
            //draw_string(10, 30, err);
            load_screen_add_string("EXT2 drv load error");
        }
    }

    m = &boot_info->modules[4];
    fb_descr = (description_driver_api_t *)load_driver_elf_mem(m->start,m->size,boot_info);

    if(fb_descr && fb_descr->type == DESCR_FILESYSTEM_DRIVER)
    {
        fs_apis[1].api = (fs_driver_api_t *)fb_descr->struct_ptr;
        fs_apis[1].type = FS_EXT2;
        fs_apis[1].api->floppy_irq_fired_ptr = &floppy_irq_fired;
        fs_apis[1].api->schedule_lock_ptr = &kernel_schedule_lock;
        fs_apis[1].api->malloc_ptr = kmalloc;
        fs_apis[1].api->free_ptr   = kfree;
        //Unix DAC: Креды активной задачи для установки владельца новых файлов
        fs_apis[1].api->get_current_cred = vfs_get_current_cred;
        if (blockdevice_driver && blockdevice_driver->enabled)
        {
            fs_apis[1].api->block = blockdevice_driver;
            fs_apis[1].api->block_device_driver_enabled = true;
        }
        else
        {
            fs_apis[1].api->block_device_driver_enabled = false;
        }
        //ACL DRV_ACL_SU: ioctl в ФС-драйвер работает мимо проверок прав VFS
        drv_user_register(fs_apis[1].api->fs_name ? fs_apis[1].api->fs_name : "ext2",
                          DESCR_FILESYSTEM_DRIVER, DRV_ACL_SU, 0);
        if(!fs_apis[1].api)
        {
            //char *err = "EXT2 drv load error";
            //draw_string(10, 230, err);
            load_screen_add_string("EXT2 drv load error");
        }
    }
    //load_screen_add_string("FB & Block & USB & Fat12 & EXT2 drivers loaded");

    //Инициализация высокоуровневых слоёв графики и звука.
    //Внешние драйверы ещё не подгружены (они грузятся позже из adrv/ по boot.cfg),
    //поэтому активируется fb-совместимый fallback поверх штатного fb_driver.
    //Позже graphic_layer_register_driver() сам переключит активный драйвер, если у него приоритет не ниже.
    init_graphic_layer();
    init_sound_layer();
}


//Единая расшифровка SND_DIAG_* для загрузочного экрана (коды - из driver_sound_layer.h,
//заполнение - в driver_main/late_init звукового драйвера, по образцу MPST_* драйвера мыши).
static void snd_report_detect(const char *drv_name, const snd_driver_t *sdrv)
{
    if (!sdrv)
    {
        load_screen_add_string("Sound Driver load error");
        return;
    }
    switch (sdrv->debug1)
    {
    case SND_DIAG_NO_HW:
        load_screen_add_string("SND %s: audio hardware not found (addr=%x)",
                               drv_name, sdrv->debug2);
        break;
    case SND_DIAG_BAD_RESOURCE:
        load_screen_add_string("SND %s: bad IO resource (val=%x)",
                               drv_name, sdrv->debug2);
        break;
    case SND_DIAG_NOT_READY:
        load_screen_add_string("SND %s: hardware not ready (val=%x)",
                               drv_name, sdrv->debug2);
        break;
    case SND_DIAG_PROBE_FAILED:
        load_screen_add_string("SND %s: hardware probe failed (val=%x)",
                               drv_name, sdrv->debug2);
        break;
    default:
        load_screen_add_string("SND %s: detect failed (diag=%d val=%x)",
                               drv_name, (int)sdrv->debug1, sdrv->debug2);
        break;
    }
}

int load_additional_drivers(cfg_file_t *cfg)
{
    int res = DRV_STATUS_OK;
    //Открываем конфигурационный файл через VFS
    //cfg_file_t *cfg = cfg_open("/config/boot/boot.cfg", FS_OPEN_READ,true);
    if (cfg < 0)
    {
        //kprintf("Boot configuration file not found\n");
        load_screen_add_string("Boot configuration file not found");
        return DRV_STATUS_LOAD_ERROR;
    }
    //Вычитываем количество драйверов функцией из config.c
    int drivers_count = cfg_read_int(cfg, "main", "startup_drivers_count", 0);
    if (drivers_count <= 0)
    {
        //cfg_close(cfg);
        return DRV_STATUS_OK;
    }
    //Выделяем временные буферы под маршалинг строк в куче Ring 0
    char *section_name = (char *)kmalloc(64);
    char *drv_name = (char *)kmalloc(64);
    char *full_drv_path = (char *)kmalloc(128);

    if (!section_name || !drv_name || !full_drv_path)
    {
        if (section_name) kfree(section_name);
        if (drv_name) kfree(drv_name);
        if (full_drv_path) kfree(full_drv_path);
        //cfg_close(cfg);
        return DRV_STATUS_LOAD_ERROR;
    }
    //На время загрузки дополнительных драйверов маскируем IRQ1 и IRQ12.
    //Драйвер мыши внутри init ведет с контроллером диалог (чтение CCB, Reset, ACK),
    //и ответ на команду 0x20 приходит как обычный байт с AUX==0
    uint8_t pic1_imr = inb(0x21);
    uint8_t pic2_imr = inb(0xA1);
    outb(0x21, pic1_imr | 0x02);   //IRQ1 - клавиатура
    outb(0xA1, pic2_imr | 0x10);   //IRQ12 - AUX

    //Последовательный перебор секций [driver_1], [driver_2]...
    for (int i = 1; i <= drivers_count; i++)
    {
        // Собираем имя целевой секции
        memset(section_name, 0, 64);
        strcpy(section_name, "driver_");

        char num_buf[16];
        itoa(i, num_buf, 10);
        strcat(section_name, num_buf);

        memset(drv_name, 0, 64);
        memset(full_drv_path, 0, 128);

        cfg_read_string(cfg, section_name, "name", "", drv_name, 64);

        //Если параметры в секции отсутствуют или повреждены - пропускаем слот
        if (drv_name[0] == '\0' /* || drv_type[0] == '\0'*/)
        {
            //kprintf("Slot [%s] parsing failed or empty\n", section_name);
            load_screen_add_string("Slot [%s] parsing failed or empty", section_name);
            continue;
        }
        //kprintf("Processing slot [%s]: type=%s, file=%s\n", section_name, drv_type, drv_name);
        //Генерируем абсолютный путь к ELF-драйверу на диске VFS
        strcpy(full_drv_path, "/adrv/");
        strcat(full_drv_path, drv_name);

        //Диспетчеризация по системному типу устройства
        description_driver_api_t *fb_descr = (description_driver_api_t *)load_driver_elf_from_disk(full_drv_path, boot_info);
        if(fb_descr && fb_descr->type > 0 && fb_descr->struct_ptr)
        {
            switch(fb_descr->type)
            {
            case DESCR_KEYBOARD_DRIVER:   //Драйвер клавиатуры
            {
                kbd_driver_api = (kbd_driver_api_t *)fb_descr->struct_ptr;
                if (!kbd_driver_api)
                {
                    res = DRV_STATUS_LOAD_ERROR;
                    //draw_string(10, 30, "KBD Driver load error");
                    load_screen_add_string("KBD Driver load error");
                    //for(;;);
                }
                else
                {
                    //Пришиваем ядерный рантайм к интерфейсу подгруженного ELF-модуля
                    kbd_driver_api->malloc_ptr = kmalloc;
                    kbd_driver_api->free_ptr   = kfree;
                    kbd_driver_api->yield_ptr  = sys_yield;
                    load_screen_add_string("Driver %s loaded ", drv_name);
                    //kprintf("Driver %s loaded and registered successfully\n", drv_name);
                }
                break;
            }
            /*case DESCR_USB_DRIVER:{
                usb_driver_api = (usb_stack_driver_api_t *)fb_descr->struct_ptr;
                if (!usb_driver_api){
                    res = DRV_STATUS_LOAD_ERROR;
                    load_screen_add_string("USB Driver load error");
                } else {
                    usb_driver_api->schedule_lock_ptr = &kernel_schedule_lock;

                    load_screen_add_string("Driver %s loaded ", drv_name);
                    load_screen_add_string("USB: VID=%x PID=%x",usb_driver_api->debug1, usb_driver_api->debug2);
                    for(;;);

                }


                break;
            }*/

            case DESCR_GRAPHICS_DRIVER:     //Графический драйвер (VESA, Geode и т.п.)
            {
                gr_driver_t *gdrv = (gr_driver_t *)fb_descr->struct_ptr;
                if (!gdrv || !gdrv->ops)
                {
                    res = DRV_STATUS_LOAD_ERROR;
                    load_screen_add_string("Graphics Driver load error");
                }
                else
                {
                    int gr_reg = graphic_layer_register_driver(gdrv);
                    load_screen_add_string("GFX: %s registered (res=%d)", drv_name, gr_reg);
                }
                break;
            }
            case DESCR_SOUND_DRIVER:       //Звуковой драйвер
            {
                snd_driver_t *sdrv = (snd_driver_t *)fb_descr->struct_ptr;
                //драйвер без pcm/mixer допустим, если отдаёт Ring 3 интерфейс
                if (!sdrv || (!sdrv->pcm && !sdrv->mixer && !sdrv->user_api))
                {
                    res = DRV_STATUS_LOAD_ERROR;
                    //Кривой модуль (ни ядровых pcm/mixer, ни Ring 3 API):
                    //расшифровываем diag - и продолжаем загрузку остальных
                    snd_report_detect(drv_name, sdrv);
                    com_puts("[SND] ");
                    com_puts(drv_name);
                    com_puts(" detect failed\n");
                }
                else
                {
                    int snd_reg = sound_layer_register_driver(sdrv);
                    if (snd_reg != SND_OK)
                    {
                        res = DRV_STATUS_LOAD_ERROR;
                        load_screen_add_string("SND %s: registration failed (res=%d)",
                                               drv_name, snd_reg);
                        com_puts("[SND] ");
                        com_puts(drv_name);
                        com_puts(" registration failed\n");
                    }
                    else if (sdrv->debug1 == SND_DIAG_OK)
                    {
                        load_screen_add_string("SND: %s -> %s", drv_name, sdrv->longname);
                        com_puts("[SND] registered res=");
                        com_puthex(snd_reg);
                        com_puts("\n");
                    }
                    else
                    {
                        snd_report_detect(drv_name, sdrv);
                        com_puts("[SND] ");
                        com_puts(drv_name);
                        com_puts(" detect failed\n");
                    }
                }
                break;
            }
            case DESCR_MOUSE_DRIVER:   //Драйвер мыши (PS/2 AUX + реестр провайдеров)
            {
                mouse_driver_api = (mouse_driver_api_t *)fb_descr->struct_ptr;
                if (!mouse_driver_api || !mouse_driver_api->poll)
                {
                    res = DRV_STATUS_LOAD_ERROR;
                    load_screen_add_string("Mouse drv %s: load error", drv_name);
                }
                else
                {
                    //Пришиваем ядерный рантайм к интерфейсу подгруженного ELF-модуля
                    mouse_driver_api->malloc_ptr = kmalloc;
                    mouse_driver_api->free_ptr   = kfree;
                    mouse_driver_api->yield_ptr  = sys_yield;
                    //Флаг IRQ12 из isr.c (оставлен для диагностики)
                    mouse_driver_api->irq_fired_ptr = &mouse_irq_fired;
                    //Кольцо AUX-байтов из isr.c: с ABI v2 драйвер забирает байты мыши через него
                    //и не читает порт 0x60 сам
                    mouse_driver_api->read_byte = kernel_mouse_read_byte;
                    mouse_driver_api->drain_ptr = kernel_i8042_drain;
                    if (mouse_driver_api->enabled)
                    {
                        //bit1 в debug6 - провайдер зарегистрирован без handshake (fallback-детект), полезно знать при отладке
                        if (mouse_driver_api->debug6 & 2)
                            load_screen_add_string("Mouse drv %s: %d dev(s), packets=%d (fallback, no handshake)",
                                                   drv_name, mouse_driver_api->debug1, mouse_driver_api->debug2);
                        else
                            load_screen_add_string("Mouse drv %s: %d dev(s), packets=%d",
                                                   drv_name, mouse_driver_api->debug1, mouse_driver_api->debug2);
                    }
                    else
                    {
                        //Расшифровка шага детекта (MPST_* из drv_format.h):
                        //Печатаем, на каком месте драйвер не увидел мышь.
                        //Грибучая отладка
                        switch (mouse_driver_api->debug4)
                        {
                        case MPST_WR_TIMEOUT:
                            load_screen_add_string("Mouse drv %s: no mouse (i8042 write timeout)", drv_name);
                            break;
                        case MPST_NO_CCB:
                            load_screen_add_string("Mouse drv %s: no mouse (i8042 not responding)", drv_name);
                            break;
                        case MPST_NO_ACK:
                            if (mouse_driver_api->debug6 & 1)
                                load_screen_add_string("Mouse drv %s: no mouse (no ACK to reset, is a mouse attached?)", drv_name);
                            else
                                load_screen_add_string("Mouse drv %s: no mouse (reset no ACK, i8042 cmds ignored)", drv_name);
                            break;
                        case MPST_NO_BT:
                            load_screen_add_string("Mouse drv %s: no mouse (no 0xAA after reset, got %x)",
                                                   drv_name, mouse_driver_api->debug5);
                            break;
                        case MPST_NO_F6:
                            load_screen_add_string("Mouse drv %s: no mouse (0xF6 defaults no ACK)", drv_name);
                            break;
                        case MPST_NO_F3:
                            load_screen_add_string("Mouse drv %s: no mouse (0xF3 rate no ACK)", drv_name);
                            break;
                        case MPST_NO_F4:
                            load_screen_add_string("Mouse drv %s: no mouse (0xF4 enable no ACK)", drv_name);
                            break;
                        default:
                            load_screen_add_string("Mouse drv %s: no mouse (ps2aux not found)", drv_name);
                            break;
                        }
                    }
                }
                break;
            }


            default:
                load_screen_add_string("Driver %s skipped (type %d not supported yet)",
                                       drv_name, fb_descr->type);
                break;
            }
        }
        else
        {
            load_screen_add_string("Driver %s not found", full_drv_path);
        }

    }

    //Возвращаем оба прерывания:
    //Клавиатура и мышь начинают жить по IRQ, байты мыши стекут в кольцо isr.c
    outb(0xA1, pic2_imr);
    outb(0x21, pic1_imr);

    kfree(section_name);
    kfree(drv_name);
    kfree(full_drv_path);
    return res;
}

// ==== Автомонтирование не-корневых файловых систем ====
//Вызывается из kernel_init_thread после загрузки всех драйверов, когда VFS уже работает.
//К этому моменту реестр блочного драйвера уже полный:
//ATA-диски (sda и его разделы) сканируются в block_init,
//USB-диски (usb0 и его разделы) регистрируются синхронно в usb_start() (usb_driver.c),
//Конфиг - /config/boot/amount.cfg (в дискетных образах файла нет,
//поэтому там автомонтирование не выполняется):
//
//  {mount_N}
//  device=(disk0,partition5)   что монтировать (два формата, см. ниже)
//  path=/home                  точка монтирования в общей ФС
//  fs=ext2                     имя ФС-драйвера (fs_name); пусто - корневая ФС
//
//device= понимает два формата:
//
//1) "(diskN,partitionM)" - портативная ссылка, не привязанная к шине:
//   disk0 - первый диск, всегда загрузочный; это тот носитель, который VFS уже
//   смонтировала корнем "/" (имя и id берём из таблицы монтирований VFS);
//   disk1.. - остальные физические диски реестра в порядке регистрации
//   (до вторичных дисков дело пока не доходило, но схема к ним готова);
//   partition1..partition4 - первые 4 логических диска MBR классического
//   DOS-носителя (первичные разделы), partition5.. - логические диски в
//   extended (DOS-нумерация: sda5/usb0p5); partition0 - диск целиком.
//   Имя устройства (sda5, usb0p5 или как его ещё назовёт блок-драйвер)
//   расшифровывается из реестра в момент монтирования, поэтому один и тот же
//   конфиг работает и при IDE-, и при USB-загрузке.
//
//2) "sda5", "usb0p1", "sdb" - прямое имя устройства в реестре блочного драйвера.
//   Такой конфиг привязан к способу загрузки; формат оставлен для совместимости
//   со старыми образами и для указания диска конкретной шины.
//
//Разделы регистрируются блок-драйвером при скане MBR/EBR (block_driver.c),
//поэтому в device можно указывать и целые диски, и разделы.

//Число в хвосте имени устройства: "sda5" -> 5, "usb0p15" -> 15,
//"sda"/"usb0" -> 0 (целый диск).
//Подряд идущие цифры строго в конце строки, поэтому "usb0p5" даёт 5, а не 0 от нуля в середине имени.
//DOS-номер раздела блок-драйвер кладёт в имя при регистрации (block_driver.c)
static uint32_t automount_name_partnum(const char *name)
{
    uint32_t len = 0;
    while (name[len]) len++;
    uint32_t val = 0, mul = 1;
    while (len > 0 && name[len - 1] >= '0' && name[len - 1] <= '9')
    {
        val += (uint32_t)(name[len - 1] - '0') * mul;
        mul *= 10u;
        len--;
    }
    return val;
}

//Разбор "(diskN,partitionM)".
//Разбор строгий: скобки, ключевые слова disk/partition, десятичные числа;
//пробелы и табы вокруг элементов допускаются.
//true - числа записаны в out_disk/out_part;
//false - device= трактуется как прямое имя устройства
static bool automount_parse_disk_spec(const char *spec, uint32_t *out_disk,
                                      uint32_t *out_part)
{
    const char *p = spec;
    if (!p) return false;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '(') return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;

    if (p[0] != 'd' || p[1] != 'i' || p[2] != 's' || p[3] != 'k') return false;
    p += 4;
    if (*p < '0' || *p > '9') return false;
    uint32_t disk = 0;
    while (*p >= '0' && *p <= '9')
    {
        disk = disk * 10u + (uint32_t)(*p - '0');
        p++;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ',') return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;

    const char *kw = "partition";
    while (*kw)
    {
        if (*p != *kw) return false;
        p++;
        kw++;
    }
    if (*p < '0' || *p > '9') return false;
    uint32_t part = 0;
    while (*p >= '0' && *p <= '9')
    {
        part = part * 10u + (uint32_t)(*p - '0');
        p++;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ')') return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '\0') return false;   //мусор после закрывающей скобки

    *out_disk = disk;
    *out_part = part;
    return true;
}

//Физический диск по номеру diskN из спецификации "(diskN,partitionM)".
//disk0 - загрузочный диск:
//VFS уже смонтировала на нём корень "/", поэтому id берём из таблицы монтирований VFS
//(vfs_get_mount_info, точка "/"), а не из подсказки BIOS.
//Если корень вдруг лежит на разделе, физдиск - его родитель.
//disk1.. - N-й физический диск реестра после загрузочного:
//Не раздел (BLK_PARTITION), не дискета (fd0/fd1/fduN) и не сам загрузочный диск.
//boot_disk_id - id загрузочного диска, посчитанный заранее в automount_filesystems
//(0xFFFFFFFF - определить не удалось, тогда diskN тоже неразрешимы)
static int automount_resolve_disk(uint32_t disk_num, uint32_t boot_disk_id,
                                  uint32_t *out_id)
{
    if (!out_id) return FS_IO_ERROR;
    if (boot_disk_id == 0xFFFFFFFFu) return FS_NOT_FOUND;

    if (disk_num == 0)
    {
        *out_id = boot_disk_id;
        return FS_OK;
    }

    block_info_t bi;
    uint32_t seen = 0;
    for (int i = 0; i < 64; i++)   //enum_devices возвращает FS_NOT_FOUND в конце
    {
        if (blockdevice_driver->enum_devices(i, &bi) != FS_OK) break;
        if (bi.flags & BLK_PARTITION) continue;               //раздел - не физический диск
        if (bi.name[0] == 'f' && bi.name[1] == 'd') continue; //fd0/fd1/fduN - дискеты
        if (bi.id == boot_disk_id) continue;                  //загрузочный уже занял disk0
        if (seen == disk_num - 1)
        {
            *out_id = bi.id;
            return FS_OK;
        }
        seen++;
    }
    return FS_NOT_FOUND;
}

//Раздел диска по DOS-номеру из спецификации "(diskN,partitionM)".
//get_partition нумерует детей подряд по регистрации (не по DOS-номерам:
//у диска с sda1+sda5 всего два ребёнка, и "пятого по счёту" не существует),
//поэтому ищем ребёнка с нужным числом в хвосте имени: 5 -> "sda5"/"usb0p5".
//part_num == 0 (диск целиком) обрабатывается до вызова
static int automount_find_disk_partition(uint32_t disk_id, uint32_t part_num,
                                         uint32_t *out_id)
{
    block_info_t bi;
    for (int i = 0; i < 64; i++)
    {
        if (blockdevice_driver->enum_devices(i, &bi) != FS_OK) break;
        if (bi.parent_id != disk_id) continue;
        if (automount_name_partnum(bi.name) == part_num)
        {
            *out_id = bi.id;
            return FS_OK;
        }
    }
    return FS_NOT_FOUND;
}

void automount_filesystems(void)
{
    cfg_file_t *cfg = cfg_open("/config/boot/amount.cfg", FS_OPEN_READ, true);
    if (!cfg)
    {
        //Нет конфига (например, дискета) - монтировать нечего
        com_puts("[AUTOMNT] no /config/boot/amount.cfg - skip\n");
        return;
    }

    char section[32], device[64], path[128], fsname[32], num_buf[16];

    //disk0 в терминах amount.cfg - загрузочный диск, на котором VFS уже смонтировала корень "/".
    //Идентификатор носителя берём из VFS:
    //Первое монтирование "/" и его drive_id (vfs_get_mount_info), затем переводим в запись
    //реестра блочного драйвера (get_info).
    //0xFFFFFFFF - определить не удалось (нет корневого монтирования или записи в реестре) -
    //diskN в спецификациях останутся неразрешимыми
    uint32_t boot_disk_id = 0xFFFFFFFFu;
    if (blockdevice_driver && blockdevice_driver->enabled && blockdevice_driver->get_info)
    {
        for (int mi = 0; mi < 8; mi++)
        {
            char mp[16];
            uint32_t root_drive = 0;
            if (vfs_get_mount_info(mi, mp, sizeof(mp), &root_drive, NULL, NULL) != FS_OK)
                break;
            if (mp[0] != '/' || mp[1] != '\0') continue;   //именно корень "/"

            block_info_t bi;
            if (blockdevice_driver->get_info(root_drive, &bi) == FS_OK)
            {
                //Корень на разделе:
                //Физдиск - родитель раздела
                boot_disk_id = (bi.flags & BLK_PARTITION) ? bi.parent_id : root_drive;
            }
            break;   //корень нашли (даже если записи в реестре нет) - дальше не ищем
        }
    }

    for (int n = 1; n <= 16; n++)
    {
        strcpy(section, "mount_");
        itoa(n, num_buf, 10);
        strcat(section, num_buf);

        cfg_read_string(cfg, section, "device", "", device, sizeof(device));
        if (device[0] == '\0') continue;   //секции нет/пуста - идём дальше
        cfg_read_string(cfg, section, "path", "", path, sizeof(path));
        cfg_read_string(cfg, section, "fs", "", fsname, sizeof(fsname));

        if (path[0] != '/')
        {
            load_screen_add_string("Automount %s: bad path", section);
            continue;
        }

        //ФС-драйвер: По имени среди зарегистрированных, пусто - корневая ФС.
        //Драйвер без fs_name опознаём по типу из реестра (ext2/fat12)
        fs_driver_api_t *fapi = NULL;
        if (fsname[0] == '\0')
        {
            fapi = main_filesystem_fs_api;
        }
        else
        {
            uint32_t want_type = 0;
            if (strcmp(fsname, "ext2") == 0) want_type = FS_EXT2;
            else if (strcmp(fsname, "fat12") == 0) want_type = FS_FAT12;
            for (int i = 0; i < FILESYSTEMS_API_MAX; i++)
            {
                if (!fs_apis[i].api) continue;
                if (fs_apis[i].api->fs_name &&
                    strcmp(fs_apis[i].api->fs_name, fsname) == 0)
                {
                    fapi = fs_apis[i].api;
                    break;
                }
                if (want_type != 0 && fs_apis[i].type == want_type)
                {
                    fapi = fs_apis[i].api;
                    break;
                }
            }
        }
        if (!fapi)
        {
            load_screen_add_string("Automount %s: fs %s not found", section, fsname);
            com_puts("[AUTOMNT] ");
            com_puts(section);
            com_puts(": fs ");
            com_puts(fsname);
            com_puts(" not found\n");
            continue;
        }

        //Блочный слой должен работать:
        //Его реестр - источник имён и разделов для обоих форматов device=
        if (!blockdevice_driver || !blockdevice_driver->enabled ||
            !blockdevice_driver->find_by_name || !blockdevice_driver->enum_devices ||
            !blockdevice_driver->get_info)
        {
            load_screen_add_string("Automount: block layer disabled");
            break;
        }
        uint32_t dev_id = 0;
        uint32_t spec_disk = 0, spec_part = 0;
        //Имя реально смонтированного устройства для сообщений (usb0p5 при USB-загрузке, sda5 при IDE)
        const char *dev_shown = device;
        if (automount_parse_disk_spec(device, &spec_disk, &spec_part))
        {
            //Портативная форма "(diskN,partitionM)":
            //Диск и раздел разрешаются по реестру в момент монтирования, конфиг не привязан к шине
            uint32_t disk_id = 0;
            char nb_disk[12], nb_part[12];
            if (automount_resolve_disk(spec_disk, boot_disk_id, &disk_id) != FS_OK)
            {
                itoa((int)spec_disk, nb_disk, 10);
                load_screen_add_string("Automount %s: no disk%s", section, nb_disk);
                com_puts("[AUTOMNT] ");
                com_puts(section);
                com_puts(": no disk");
                com_puts(nb_disk);
                com_puts("\n");
                continue;
            }
            if (spec_part == 0)
            {
                dev_id = disk_id;   //partition0 - диск целиком
            }
            else if (automount_find_disk_partition(disk_id, spec_part, &dev_id) != FS_OK)
            {
                //Раздела с таким DOS-номером на диске нет (таблицы разделов нет,
                //partitionN за пределами MBR/EBR и т.п.)
                itoa((int)spec_disk, nb_disk, 10);
                itoa((int)spec_part, nb_part, 10);
                load_screen_add_string("Automount %s: no partition%s on disk%s",
                                       section, nb_part, nb_disk);
                com_puts("[AUTOMNT] ");
                com_puts(section);
                com_puts(": no partition ");
                com_puts(nb_part);
                com_puts(" on disk");
                com_puts(nb_disk);
                com_puts("\n");
                continue;
            }
        }
        else if (blockdevice_driver->find_by_name(device, &dev_id) != FS_OK)
        {
            //Прямое имя (формат 2) не нашлось в реестре
            load_screen_add_string("Automount %s: no device %s", section, device);
            com_puts("[AUTOMNT] ");
            com_puts(section);
            com_puts(": no device ");
            com_puts(device);
            com_puts("\n");
            continue;
        }

        //Реальное имя устройства из реестра - его и показываем в сообщениях
        block_info_t mnt_bi;
        if (blockdevice_driver->get_info(dev_id, &mnt_bi) == FS_OK && mnt_bi.name[0])
            dev_shown = mnt_bi.name;

        int r = vfs_mount(path, fapi, dev_id);
        if (r == VFS_STATUS_OK)
        {
            load_screen_add_string("Mounted %s on %s (%s)", dev_shown, path,
                                   fapi->fs_name ? fapi->fs_name : fsname);
            com_puts("[AUTOMNT] ");
            com_puts(path);
            com_puts(" <- ");
            com_puts(dev_shown);
            com_puts("\n");
        }
        else
        {
            load_screen_add_string("Automount %s: error %d", path, r);
            com_puts("[AUTOMNT] ");
            com_puts(path);
            com_puts(" error ");
            com_puthex((uint32_t)r);
            com_puts("\n");
        }
    }
    cfg_close(cfg);
}

