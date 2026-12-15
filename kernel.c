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

#include "include-kernel/kernel.h"
#include "include-kernel/gdt.h"
#include "include-kernel/bootinfo.h"
#include "include-kernel/lib.h"
#include "include-kernel/draw.h"
#include "include-kernel/font_data.h"
#include "include-kernel/font.h"
#include "include-kernel/locale.h"
#include "include-kernel/task.h"
#include "include-kernel/pmm.h"
#include "include-kernel/vmm.h"
#include "include-kernel/debug.h"
#include "include-kernel/comdebug.h"
#include "include-kernel/ports_io.h"
#include "include-kernel/hardware.h"
#include "include-kernel/kernel_heap.h"
#include "include-kernel/kconsole.h"
#include "include-kernel/vfs.h"
#include "drivers/include_drivers/drv_format.h"
#include "drivers/fat12_driver/include/fat12_internal.h"
#include "drivers/ext2_driver/include/ext2_internal.h"
#include "include-kernel/font.h"
#include "include-kernel/locale.h"
#include "include-kernel/font_vga.h"
#include "include-kernel/kload_screen.h"
#include "include-kernel/vbe_rm.h"



void _start(void)
{
    /*
    // === Экстренный debug-вывод прямо в LFB, до любой инициализации ===
    volatile uint32_t *bi = (volatile uint32_t *)0x5000;
    uint32_t fb    = bi[3];   // BOOT_FRAMEBUFFER = 12 = offset 12
    uint32_t pit_  = bi[4];
    uint32_t w     = bi[5];
    uint32_t h     = bi[6];
    uint32_t bpp_  = bi[7];

    // Заливаем первые 100 строк красным — сигнал "ядро стартовало"
    if (fb >= 0x1000000 && w > 0 && h > 0 && bpp_ >= 24) {
        uint8_t *p = (uint8_t *)fb;
        uint32_t bytes_pp = bpp_ / 8;
        for (uint32_t y = 0; y < 100; y++) {
            for (uint32_t x = 0; x < w; x++) {
                uint8_t *px = p + y * pit_ + x * bytes_pp;
                px[0] = 0; px[1] = 0; px[2] = 0xFF;   // красный
                if (bytes_pp == 4) px[3] = 0;
            }
        }
    }

    for (;;);
    */


    extern char _bss_start, _bss_end;
    memset(&_bss_start, 0, &_bss_end - &_bss_start);

    //Получаем параметры VBE
    boot_info_t *info = (boot_info_t*)0x0;

    asm volatile("movl %%ebx,%0" : "=r"(info));

    //uint32_t local_ebx;
    //asm volatile("movl %%ebx, %0" : "=r"(local_ebx));

    //char *bss = bss_start;
    //while (bss < kernel_end) {
    //*bss++ = 0;
    //}

    //debug_kernel_dump_bootinfo((void*)local_ebx);

    //boot_info = (boot_info_t*)local_ebx;
    //outb(0xE9, 'A');
    com_init();
    com_puts("[KERNEL] Starting...\n");

    bootinfo_init(info);

    //Real-mode трамплин VBE - копия машинного блоба на физический 0x4000.
    //Пейджинг ещё выключен, поэтому запись идёт напрямую в физическую память, позже identity-map
    //накроет эту область, и трамплин станет доступен драйверам через
    //gr_driver_t.vbe_rm_exec_ptr (смена режима на ходу)
    vbe_rm_init();
    //com_puts("[VBE_RM] trampoline installed at 0x4000\n");


    if(boot_info)
    {
        lfb_addr = boot_info->framebuffer;
        pitch    = boot_info->pitch;
        bytes_pp = boot_info->bpp / 8;
        //for(;;);
    }

    font_vga_init();
    /*
        com_puts("[FONT] glyph_count=");  com_puthex(g_vga_font.glyph_count);
        com_puts(" g[128].cp=");          com_puthex(g_vga_glyphs[128].codepoint);
        com_puts(" g[128].rows=");        com_puthex((uint32_t)g_vga_glyphs[128].rows);
        com_puts(" fallback=");           com_puthex((uint32_t)g_vga_font.fallback);
        com_puts("\n");
    */
    //draw_hex_dword((uint32_t)boot_info, 20, 100);
    //draw_hex_dump_spaced(0x5200,64,0,150);

    asm volatile("cli");
    //for(;;);


    //fill_screen(0xFF, 0x1, 0x1);
    //for(;;);

    //draw_string(0, 232, boot_info->modules[2].name);
    //draw_hex_dword(boot_info->bpp, 20, 50);
    //draw_hex_dword(boot_info->pitch, 20, 60);
    //draw_hex_dword(boot_info->framebuffer, 20, 70);
    //draw_hex_dword(boot_info->graphics_flags, 20, 80);
//for(;;);

    //com_puts("[KERNEL] VBE Framebuffer addr: ");
    //com_puthex(boot_info->framebuffer);
    //com_puts("\n");

    //for(;;);

    //com_puts("[KERNEL] VBE flags: ");
    //com_puthex(boot_info->graphics_flags);
    //com_puts("\n");

    //com_puts("[KERNEL] VBE Width: ");
    //com_puthex(boot_info->width);
    //com_puts("\n");

    //com_puts("[KERNEL] VBE Height: ");
    //com_puthex(boot_info->height);
    //com_puts("\n");

    //com_puts("[KERNEL] VBE BPP: ");
    //com_puthex(boot_info->bpp);
    //com_puts("\n");

    //draw_hex_dump_spaced((void *)0x5200,64,0,150);
    //draw_hex_dump_spaced((void *)boot_info->modules,64,0,450);

    syscalls_table_init();

    gdt_init();

    tss_init();

    update_tss_esp0(STACK_ADDRESS); // адрес стека ядра

    // ---- Инициализация IDT и PIC ----
    idt_init();      // заполнение и загрузка IDT
    pic_init();      // перенастройка PIC
    pit_init();

    // ---- Берем карту памяти из загрузчика ----
    uint16_t num_entries = *(uint16_t*)0x6000;
    struct e820_entry *entries = (struct e820_entry*)0x6002;

    // ---- Инициализация физического аллокатора памяти ----
    pmm_init(num_entries, entries);

    // ---- Инициализация Virtual Memory Manager ----
    vmm_init(/*lfb_addr*/);

    acpi_init();

    // ---- Попытка поиска адреса линейного фреймбуффера в памяти -----
    uint32_t total_mem = pmm_get_total_memory();
    has_lfb = (boot_info->graphics_flags & 1);  // Загрузчик stage2 должен определить наличие еще при установке VBE и передать сюда бит
    //Попробуем определить адрес начала фреймбуффера
    graphics_init_uma_address(total_mem, has_lfb, lfb_addr);

    //Попробуем принудительно поискать карту S3 Trio64, если мы вдруг оказались в 86box и офигели от отсутствия линейного фреймбуффера
    //find_and_prepare_s3_trio64();

    uint32_t fb_phys = graphics_get_fb_phys_addr();
    uint32_t fb_size = has_lfb ? boot_info->pitch * boot_info->height : (16 * 1024 * 1024);

    //uint32_t vga_phys = 0x000A0000;
    //uint32_t vga_size = 0x00020000;

    //Замапим память под фреймбуфер чтоб процессор не блевал PageFault'ами
    vmm_map_pages(fb_phys,fb_size);

    //draw_string(10,300,"Update FB");
    //Подновим адрес фреймбуффера в структуре bootinfo, если он, вдруг, изменился
    boot_info->framebuffer = fb_phys;
    lfb_addr = fb_phys;


    //draw_string(0, 232, boot_info->modules[2].name);
    /*draw_hex_dword(boot_info->bpp, 20, 50);
    draw_hex_dword(boot_info->pitch, 20, 60);
    draw_hex_dword(boot_info->framebuffer, 20, 70);
    draw_hex_dword(boot_info->graphics_flags, 20, 80);
    */
    //for(;;);

    fill_screen(0xFF, 0xF, 0xF);
    //com_puts("[KERNEL] Screen filled.\n");

    //uint32_t aaaa = find_s3_trio64_lfb();
    //com_puts("[KERNEL] find_s3_trio64_lfb addr: ");
    //com_puthex(aaaa);
    //com_puts("\n");

    //uint32_t gaa = get_geode_gx1_framebuffer_address();
    //com_puts("[KERNEL] get_geode_gx1_framebuffer_address: ");
    //com_puthex(gaa);
    //com_puts("\n");

    //vmm_init_fb(0xDF000000, 4 * 1024 * 1024);

    /*
    volatile uint8_t* vram = (volatile uint8_t*)0xDF000000;
    for(uint32_t offset = 0; offset < 2000; offset += 1){
        vram[offset] = 0xF; // Рисуем пиксель в обход окон VESA
    }*/
    //test_draw_lfb();

    //draw_hex_dword(pmm_get_total_memory(), 20, 100);

    //uint32_t gms = graphics_get_uma_address();
    //draw_hex_dword(fb_phys, 20, 110);
    //draw_hex_dword(fb_size, 20, 120);

    //com_puts("[KERNEL] Normal Stop all\n");
    //for(;;);

    //draw_string(10,310,"Update TSS");
    update_tss_esp0(STACK_ADDRESS);

    kernel_load_animation_start();

    load_screen_add_string("VBE mode: %dx%d %d bpp LFB:0x%x", boot_info->width, boot_info->height, boot_info->bpp,boot_info->framebuffer);
    //draw_string(10,320,"Init tasking");
    init_tasking();

    //drivers_init();

    //init_kernel_schedule_lock = 1;
    //__asm__ __volatile__("sti");

    //drivers_init();
    //int r = vfs_init_system();

    //extern void kernel_init_thread(void);

//init_kernel_schedule_lock = 1;
    /*



        drivers_init();
        kconsole_init();

        //__asm__ __volatile__("sti" ::: "memory");

        //com_puts("[KERNEL THREAD] System Init Thread started successfully!\n");
        //Инициализация драйверов дисковода и VFS
        //Планировщик в этот момент работает, прерывание 32 тикает фоном
        //Драйвер ФС сам переключает свой локальный schedule_lock на время чтения портов
        int r = vfs_init_system();

        //Выводим статус монтирования на COM-порт или дебаг-область
        //com_puts("[KERNEL THREAD] VFS Init Status: ");
        //com_puthex(r);
        //com_puts("\n");

        if(r == VFS_STATUS_OK){
            //kprintf("Open boot config...");

            cfg_file_t *cfg = cfg_open("/config/boot/boot.cfg", FS_OPEN_READ,true);


            //kprintf("OK\n");

            init_standard_locales();

            kconsole_reconfigure(cfg);



            int adddrv_status = load_additional_drivers(cfg);
            if(adddrv_status != DRV_STATUS_OK){
                //com_puts("[KERNEL THREAD] Additional drv load error: ");
                //com_puthex(adddrv_status);
                //com_puts("\n");
            }
            cfg_close(cfg);
        } else {

        }
    */

    //draw_hex_dword(console_bgcolor, 20, 50);
    //for(;;);

    //for(;;);


    //draw_string(0, 242, boot_info->modules[1].name);
//draw_hex_dword(fb->debug1, 20, 280);
//draw_hex_dword(console_bgcolor, 20, 300);
    //for(;;);

    //Инит потока ядра как отдельной задачи в пространстве ядра
    init_kernel_schedule_lock = 1;
    create_kernel_thread((uint32_t)kernel_init_thread);
    init_kernel_schedule_lock = 0;
//for(;;);
    update_tss_esp0(STACK_ADDRESS);

    //kernel_schedule_lock = 1;
    //draw_hex_dword(r, 310, 650);
    //kernel_schedule_lock = 0;
    //kernel_schedule_lock = 1;
//kprintf("OK\n");





    /*
    //filesystem test
    uint8_t buffer[8];
    uint8_t write_buffer[8] = {'1', '2', '3', '4', '5', '6', '7', '8'};
    uint8_t read_back_buffer[8];
    //kernel_schedule_lock = 1;
    r = vfs_mkdir("/dir2");
    draw_hex_dword(r, 110, 170);

    draw_hex_dump_spaced(main_filesystem_fs_api->debug_buf,8,310,660);

    int fd_write = vfs_open("/dir2/test.txt", FS_OPEN_CREATE | FS_OPEN_WRITE);
    draw_hex_dword(fd_write, 10, 180); // Дескриптор файла записи

    int bytes_written = vfs_write(fd_write, write_buffer, 8);
    draw_hex_dword(bytes_written, 10, 190); // Ожидаем 8
    r = vfs_close(fd_write);
    draw_hex_dword(r, 10, 200); // Ожидаем 0

    // ОТКРЫВАЕМ КОРНЕВОЙ КАТАЛОГ ЖЕСТКОГО ДИСКА
    int dir_fd = vfs_open("/dir2", FS_OPEN_READ);
    draw_hex_dword(dir_fd, 120, 220);
    draw_string(120, 240, "Listing dir:");
    if (dir_fd >= 0) {
        fs_dirent_t entry;
        int current_y = 250;
        while (vfs_readdir(dir_fd, &entry) == FS_OK) {
                draw_hex_dword(entry.inode, 120, current_y);
                draw_string(220, current_y, entry.name);
                current_y += 10;
                if (current_y > 650) break;
        }
        current_y += 10;
        r = vfs_readdir(dir_fd, &entry);
        draw_hex_dword(r, 120, current_y);
        //ЗАКРЫВАЕМ КАТАЛОГ
        vfs_close(dir_fd);
    }
    */

    // --------
    //init_kernel_schedule_lock = 0;
    //com_puts("[KERNEL] Normal start progs\n");
    //draw_string(10,340,"Prepare to start progs");

    //task_t *task1;
    //task_t *task2;

    //task1=create_task(USER_VA_BASE);
    //task2=create_task(USER_VA_BASE);

    //draw_string(10,350,"Tasks created");

    //load_user_program(task1,USER_VA_BASE,user_prog,sizeof(user_prog));
    //load_user_program(task2,USER_VA_BASE,user_prog2,sizeof(user_prog2));
    //task_spawn_builtin(USER_VA_BASE, user_prog, sizeof(user_prog));
    //task_spawn_builtin(USER_VA_BASE, user_prog2, sizeof(user_prog2));
    //init_kernel_schedule_lock = 1;
    //task_spawn_from_file("/hello.bin", USER_VA_BASE);
    //com_puts("[KERNEL] hello.bin started\n");
    //update_tss_esp0(STACK_ADDRESS);

    //draw_string(10,360,"Tasks loaded");

    task_t *first=get_first_task();

    //for(;;);
    if(first)
    {

        current_task=first;

        current_task->state=TASK_RUNNING;
        vmm_switch_directory(current_task->page_dir_phys);
        update_tss_esp0(current_task->kernel_stack);

        //init_kernel_schedule_lock = 0;
        //asm volatile("sti");
        switch_task(current_task->esp);
    }

    for(;;);

}




void switch_to_usermode(uint32_t entry)
{
    asm volatile(
        "cli\n"
        "mov $0x23, %%ax\n"
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "mov %%ax, %%fs\n"
        "mov %%ax, %%gs\n"
        "push $0x23\n"
        "push $0x90000\n"
        "pushf\n"
        "pop %%eax\n"
        "or $0x200, %%eax\n"
        "push %%eax\n"
        "push $0x1B\n"
        "push %0\n"

        "iret"
        : : "r"(entry) : "memory", "eax", "edx"
    );
}






