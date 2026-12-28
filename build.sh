#!/bin/bash
set -e

GREEN='\033[0;32m'
NC='\033[0m'


echo -e "${GREEN}=== Building bootloader stages and kernel ===${NC}"

# ---- Компиляция загрузчиков ----
nasm -f bin boot_720.asm -o bin/boot_720.bin
nasm -f bin boot_1440.asm -o bin/boot_1440.bin
nasm -f bin boot_hdd.asm -o bin/boot_hdd.bin
nasm -f bin f12ld.asm -o bin/f12ld.bin
nasm -f bin hddld.asm -o bin/hddld.bin

#xxd -l 16 bin/f12ld.bin

# ---- Дополнение Stage2 до 8 КБ ----
STAGE2_SIZE=16384
echo "STAGE2 SIZE $STAGE2_SIZE"
dd if=bin/f12ld.bin of=bin/f12ld.pad bs=1 count=16384 conv=sync

mv bin/f12ld.pad bin/f12ld.bin

#dd if=bin/hddld.bin of=bin/hddld.pad bs=1 count=8192 conv=sync
#mv bin/hddld.pad bin/hddld.bin
#STAGE2_SIZE=16384   # 32 сектора

#for F in bin/f12ld.bin bin/hddld.bin; do
#    sz=$(stat -f%z "$F" 2>/dev/null || stat -c%s "$F")
#    if [ "$sz" -gt "$STAGE2_SIZE" ]; then
#        echo "ERROR: $F is $sz bytes, exceeds $STAGE2_SIZE"
#        exit 1
#    fi
#    dd if="$F" of="$F.pad" bs=1 count="$STAGE2_SIZE" conv=sync 2>/dev/null
#    mv "$F.pad" "$F"
#done


# ---- Флаги компиляции ----
if command -v i686-elf-gcc &> /dev/null; then
    CC=i686-elf-gcc
    LD=i686-elf-ld
    OBJCOPY=i686-elf-objcopy

    # -march=i386 принудительно запрещает компилятору использовать инструкции Pentium Pro (включая cmov)
    KERNEL_CCFLAGS="-m32 -march=i386 -ffreestanding -nostdlib"
    DRVFLAGS="-m32 -march=i386 -ffreestanding -fno-common -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables"
    #USER_CCFLAGS="-m32 -march=i386 -ffreestanding -nostdlib -fno-stack-protector -fno-pie -mstringop-strategy=loop -fno-builtin"
    USER_CCFLAGS="-m32 -march=i386 -ffreestanding -nostdlib -Os -fno-stack-protector -fno-toplevel-reorder -fno-pie -fno-common -mstringop-strategy=loop -fno-builtin -DCOMPILE_BIN -DSEFET_OS"
    USER_CCFLAGS_ELF="-m32 -march=i386 -ffreestanding -fPIE -fno-stack-protector -fno-builtin -Os -DSEFET_OS"
    USER_LDFLAGS_ELF="-m elf_i386 -pie -e _start"

else
    echo "Error: i686-elf-gcc not found."
    exit 1
fi

$CC $KERNEL_CCFLAGS -static -c kernel.c -o bin/kernel.o
$CC $KERNEL_CCFLAGS -static -c draw.c -o bin/draw.o
$CC $KERNEL_CCFLAGS -Iinclude -c isr.c -o bin/isr.o
$CC $KERNEL_CCFLAGS -Iinclude -c syscalls.c -o bin/syscall.o
$CC $KERNEL_CCFLAGS -Iinclude -c font_data.c -o bin/font_data.o
$CC $KERNEL_CCFLAGS -Iinclude -c gdt.c -o bin/gdt.o
$CC $KERNEL_CCFLAGS -Iinclude -c task.c -o bin/task.o
$CC $KERNEL_CCFLAGS -Iinclude -c kernel_heap.c -o bin/kernel_heap.o
$CC $KERNEL_CCFLAGS -Iinclude -c pmm.c -o bin/pmm.o
$CC $KERNEL_CCFLAGS -Iinclude -c vmm.c -o bin/vmm.o
$CC $KERNEL_CCFLAGS -Iinclude -c lib.c -o bin/lib.o
$CC $KERNEL_CCFLAGS -Iinclude -c debug.c -o bin/debug.o
$CC $KERNEL_CCFLAGS -Iinclude -c bootinfo.c -o bin/bootinfo.o
#$CC $KERNEL_CCFLAGS -Iinclude -c driver.c -o bin/driver.o
$CC $KERNEL_CCFLAGS -Iinclude -c driver_elf.c -o bin/driver_elf.o
#$CC $KERNEL_CCFLAGS -Iinclude -c kernel_symbols.c -o bin/kernel_symbols.o
$CC $KERNEL_CCFLAGS -Iinclude -c use_drivers.c -o bin/use_drivers.o
$CC $KERNEL_CCFLAGS -Iinclude -c ports_io.c -o bin/ports_io.o
$CC $KERNEL_CCFLAGS -Iinclude -c comdebug.c -o bin/comdebug.o
$CC $KERNEL_CCFLAGS -Iinclude -c hardware.c -o bin/hardware.o
$CC $KERNEL_CCFLAGS -Iinclude -c vfs.c -o bin/vfs.o
$CC $KERNEL_CCFLAGS -Iinclude -c kconsole.c -o bin/kconsole.o
$CC $KERNEL_CCFLAGS -Iinclude -c config.c -o bin/config.o
$CC $KERNEL_CCFLAGS -Iinclude -c kbd_translate.c -o bin/kbd_translate.o
$CC $KERNEL_CCFLAGS -Iinclude -c font.c -o bin/font.o
$CC $KERNEL_CCFLAGS -Iinclude -c locale.c -o bin/locale.o
$CC $KERNEL_CCFLAGS -Iinclude -c font_vga.c -o bin/font_vga.o
$CC $KERNEL_CCFLAGS -Iinclude -c kpanic.c -o bin/kpanic.o
$CC $KERNEL_CCFLAGS -Iinclude -c kload_screen.c -o bin/kload_screen.o
$CC $KERNEL_CCFLAGS -Iinclude -c usb_registry.c -o bin/usb_registry.o
$CC $KERNEL_CCFLAGS -Iinclude -c drv_user.c -o bin/drv_user.o
$CC $KERNEL_CCFLAGS -Iinclude -c ksha256.c -o bin/ksha256.o
$CC $KERNEL_CCFLAGS -Iinclude -c graphic_layer.c -o bin/graphic_layer.o
$CC $KERNEL_CCFLAGS -Iinclude -c sound_layer.c -o bin/sound_layer.o
$CC $KERNEL_CCFLAGS -Iinclude -c vbe_rm.c -o bin/vbe_rm.o
$CC $KERNEL_CCFLAGS -Iinclude -c wm_user.c -o bin/wm_user.o

nasm -f elf32 isr.asm -o bin/isr_asm.o
nasm -f elf32 vbe_rm_blob.asm -o bin/vbe_rm_blob.o
#nasm -f elf32 switch.asm -o bin/switch.o
#nasm -f elf32 idle_loop.asm -o bin/idle_loop.o
#nasm -f elf32 font_data.asm -o bin/font_data.o

#   -----   Драйвера   -----
$CC $DRVFLAGS -fno-pie -c lib.c  -o bin/dlib.o
# framebuffer driver
$CC $DRVFLAGS -fno-pie -c drivers/fb_driver/fb_driver.c  -o bin/fb_driver.o
#$CC $DRVFLAGS -fno-pie -c drivers/fb_driver/font_data_driver.c -o bin/font_data_driver.o
$CC $DRVFLAGS -fno-pie -c font.c -o bin/d_font.o
#$CC $DRVFLAGS -fno-pie -c locale.c -o bin/d_locale.o
nasm -f elf32 drivers/fb_driver/fb_start.asm -o bin/fb_start.o

# fat12 filesystem driver
$CC $DRVFLAGS -fno-pie -c drivers/fat12_driver/fat12_driver.c  -o bin/fat12_driver.o
#$CC $DRVFLAGS -fno-pie -c drivers/fat12_driver/fat12_cluster.c  -o bin/fat12_cluster.o
$CC $DRVFLAGS -fno-pie -c drivers/fat12_driver/fat12_disk.c  -o bin/fat12_disk.o
$CC $DRVFLAGS -fno-pie -c drivers/fat12_driver/fat12_boot.c  -o bin/fat12_boot.o
$CC $DRVFLAGS -fno-pie -c drivers/fat12_driver/fat12_fdc.c  -o bin/fat12_fdc.o
$CC $DRVFLAGS -fno-pie -c drivers/fat12_driver/fat12_dma.c  -o bin/fat12_dma.o
$CC $DRVFLAGS -fno-pie -c ports_io.c  -o bin/drv_ports_io.o
nasm -f elf32 drivers/fat12_driver/fat12_start.asm -o bin/fat12_start.o

# ext2 filesystem driver
$CC $DRVFLAGS -fno-pie -c drivers/ext2_driver/ext2_driver.c  -o bin/ext2_driver.o
$CC $DRVFLAGS -fno-pie -c drivers/ext2_driver/ext2_disk.c  -o bin/ext2_disk.o
nasm -f elf32 drivers/ext2_driver/ext2_start.asm -o bin/ext2_start.o

# keyboard ps/2 driver
$CC $DRVFLAGS -fno-pie -c drivers/kbd_driver/kbd_driver.c  -o bin/kbd_driver.o
nasm -f elf32 drivers/kbd_driver/kbd_start.asm -o bin/kbd_start.o

# mouse driver
$CC $DRVFLAGS -fno-pie -c drivers/mouse/mouse.c  -o bin/mouse_d.o
nasm -f elf32 drivers/mouse/mouse_start.asm -o bin/mouse_d_start.o

# vesa framebuffer driver (simplefb-модель: LFB из bootinfo + смена режима через vbe_rm)
$CC $DRVFLAGS -fno-pie -c drivers/vesa_fb/vesa_fb.c  -o bin/vesa_fb.o
nasm -f elf32 drivers/vesa_fb/vesa_start.asm -o bin/vesa_start.o

# geode graphic driver (на базе драйвера VESA: LFB из bootinfo + смена режима через vbe_rm)
$CC $DRVFLAGS -fno-pie -c drivers/geode_gx1_graphic_driver/geodegx.c  -o bin/geodegx.o
nasm -f elf32 drivers/geode_gx1_graphic_driver/geode_start.asm -o bin/geode_start.o

# block device driver
$CC $DRVFLAGS -fno-pie -c drivers/block_driver/block_driver.c  -o bin/block_driver.o
$CC $DRVFLAGS -fno-pie -c drivers/block_driver/block_fdc.c     -o bin/block_fdc.o
$CC $DRVFLAGS -fno-pie -c drivers/block_driver/block_floppy.c  -o bin/block_floppy.o
nasm -f elf32 drivers/block_driver/block_start.asm -o bin/block_start.o

# usb layer driver
$CC $DRVFLAGS -fno-pie -c drivers/usb_driver/usb_core.c  -o bin/usb_core.o
$CC $DRVFLAGS -fno-pie -c drivers/usb_driver/usb_uhci.c  -o bin/usb_uhci.o
$CC $DRVFLAGS -fno-pie -c drivers/usb_driver/usb_msc.c  -o bin/usb_msc.o
#$CC $DRVFLAGS -fno-pie -c drivers/usb_driver/usb_hub.c  -o bin/usb_hub.o
#$CC $DRVFLAGS -fno-pie -c drivers/usb_driver/usb_hcd.c  -o bin/usb_hcd.o
$CC $DRVFLAGS -fno-pie -c drivers/usb_driver/usb_ehci.c  -o bin/usb_ehci.o
$CC $DRVFLAGS -fno-pie -c drivers/usb_driver/usb_driver.c  -o bin/usb_driver.o
nasm -f elf32 drivers/usb_driver/usb_start.asm -o bin/usb_start.o

# ac97 audio driver (Intel ICHx bus master, QEMU -device AC97)
$CC $DRVFLAGS -fno-pie -c drivers/ac97_driver/ac97_driver.c -o bin/ac97_driver.o
nasm -f elf32 drivers/ac97_driver/ac97_start.asm -o bin/ac97_start.o

# sb16 audio driver (Sound Blaster 16: QEMU -device sb16, Geode GX1/VSA)
$CC $DRVFLAGS -fno-pie -c drivers/sb16_driver/sb16_driver.c -o bin/sb16_driver.o
nasm -f elf32 drivers/sb16_driver/sb16_start.asm -o bin/sb16_start.o

#Линковка драйверов
$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld bin/fb_start.o \
bin/fb_driver.o bin/dlib.o bin/d_font.o -o bin/fb_driver.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
bin/vesa_start.o bin/vesa_fb.o bin/dlib.o -o bin/vesa_fb.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
bin/geode_start.o bin/geodegx.o bin/dlib.o -o bin/geodegx.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
bin/fat12_start.o bin/fat12_driver.o bin/dlib.o bin/fat12_disk.o \
bin/fat12_boot.o bin/fat12_fdc.o bin/fat12_dma.o bin/drv_ports_io.o -o bin/fat12_driver.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld bin/ext2_start.o bin/ext2_driver.o \
bin/ext2_disk.o bin/drv_ports_io.o bin/dlib.o -o bin/ext2_driver.elf
#$OBJCOPY -O binary bin/fb_driver.elf bin/fb_driver.bin

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld bin/kbd_start.o bin/kbd_driver.o \
bin/drv_ports_io.o bin/dlib.o -o bin/kbd_driver.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld bin/mouse_d_start.o bin/mouse_d.o \
bin/drv_ports_io.o bin/dlib.o -o bin/mouse_driver.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
bin/block_start.o bin/block_driver.o bin/block_fdc.o bin/block_floppy.o \
bin/drv_ports_io.o bin/dlib.o -o bin/block_driver.elf

#$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
#bin/usb_start.o bin/usb_core.o bin/usb_uhci.o bin/usb_msc.o bin/usb_hub.o bin/usb_hcd.o \
#bin/ehci_core.o bin/usb_driver.o bin/drv_ports_io.o bin/dlib.o -o bin/usb_driver.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
bin/usb_start.o bin/usb_core.o bin/usb_uhci.o bin/usb_msc.o bin/usb_ehci.o bin/usb_driver.o \
 bin/drv_ports_io.o bin/dlib.o -o bin/usb_driver.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
bin/ac97_start.o bin/ac97_driver.o bin/drv_ports_io.o bin/dlib.o -o bin/ac97.elf

$LD -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
bin/sb16_start.o bin/sb16_driver.o bin/drv_ports_io.o bin/dlib.o -o bin/sb16.elf


#Линковка ядра
$LD -m elf_i386 -T kernel.ld -o bin/kernel.bin bin/kernel.o bin/lib.o bin/draw.o \
bin/pmm.o bin/vmm.o bin/isr.o bin/syscall.o bin/isr_asm.o bin/font_data.o bin/gdt.o \
bin/task.o bin/debug.o bin/bootinfo.o bin/driver_elf.o bin/use_drivers.o bin/kernel_heap.o \
bin/comdebug.o bin/ports_io.o bin/hardware.o bin/vfs.o bin/kconsole.o bin/config.o \
bin/kbd_translate.o bin/font.o bin/locale.o bin/font_vga.o bin/kpanic.o bin/kload_screen.o \
bin/usb_registry.o bin/drv_user.o bin/wm_user.o bin/ksha256.o bin/graphic_layer.o bin/sound_layer.o bin/vbe_rm.o bin/vbe_rm_blob.o

#Сборка отладочного ELF-файла ядра для lldb
$LD -m elf_i386 -T kernel_elf.ld -o bin/kernel.elf bin/kernel.o bin/lib.o bin/draw.o \
bin/pmm.o bin/vmm.o bin/isr.o bin/syscall.o bin/isr_asm.o bin/font_data.o bin/gdt.o \
bin/task.o bin/debug.o bin/bootinfo.o bin/driver_elf.o bin/use_drivers.o bin/kernel_heap.o \
bin/comdebug.o bin/ports_io.o bin/hardware.o bin/vfs.o bin/kconsole.o bin/config.o \
bin/kbd_translate.o bin/font.o bin/locale.o bin/font_vga.o bin/kpanic.o bin/kload_screen.o \
bin/usb_registry.o bin/drv_user.o bin/wm_user.o bin/ksha256.o bin/graphic_layer.o bin/sound_layer.o bin/vbe_rm.o bin/vbe_rm_blob.o


# Сборка USERSPACE

echo -e "${GREEN}=== Building userspace libraries and applications ===${NC}"
# Рантайм-заглушка точки входа (entry.asm)
#nasm -f elf32 userspace/lib/entry.asm -o bin/u_entry.o

# Си-библиотека пользовательских оберток (ustd.c)
$CC $USER_CCFLAGS -c userspace/lib/ustd.c -o bin/u_std.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/ustd.c -o bin/u_std_elf.o
#Библиотека драйверного ioctl-интерфейса (SYS_DRV_*)
$CC $USER_CCFLAGS -c userspace/lib/udrv.c -o bin/u_udrv.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/udrv.c -o bin/u_udrv_elf.o
#Общая аудио-библиотека (активный драйвер через drv_open("sound"), SND_UOP_*)
$CC $USER_CCFLAGS -c userspace/lib/uaudio.c -o bin/u_uaudio.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/uaudio.c -o bin/u_uaudio_elf.o
#Библиотека работы с памятью для пользовательских приложений
$CC $USER_CCFLAGS -c userspace/lib/umemory.c -o bin/u_memory.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/umemory.c -o bin/u_memory_elf.o
#Библиотечка стандартных функций
$CC $USER_CCFLAGS -c lib.c -o bin/u_lib.o
$CC $USER_CCFLAGS_ELF -c lib.c -o bin/u_lib_elf.o
#SHA-256 и схема паролей users.cfg - общий модуль ядра и юзерспейса (как lib.c):
#его использует и login, и SYS_CHUSER внутри ядра
$CC $USER_CCFLAGS -c ksha256.c -o bin/u_ksha256.o
$CC $USER_CCFLAGS_ELF -c ksha256.c -o bin/u_ksha256_elf.o
#Библиотечка чтения секционированных конфигов
$CC $USER_CCFLAGS -c userspace/lib/uconfig.c -o bin/u_uconfig.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/uconfig.c -o bin/u_uconfig_elf.o
#Библиотечка работы с изображениями
#uimage собирается с -O2 вместо общего -Os, для усккорения
$CC $USER_CCFLAGS -O2 -c userspace/lib/uimage.c -o bin/u_uimage.o
$CC $USER_CCFLAGS_ELF -O2 -c userspace/lib/uimage.c -o bin/u_uimage_elf.o
#Библиотечка работы с устройствами
$CC $USER_CCFLAGS -c userspace/lib/udevices.c -o bin/u_udevices.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/udevices.c -o bin/u_udevices_elf.o
#Библиотечка графической информации (SYS_GRAPH_INFO)
$CC $USER_CCFLAGS -c userspace/lib/ugraph.c -o bin/u_ugraph.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/ugraph.c -o bin/u_ugraph_elf.o
#Библиотечка мыши (SYS_MOUSE_* обертки)
$CC $USER_CCFLAGS -c userspace/lib/mouse.c -o bin/u_mouse.o
$CC $USER_CCFLAGS_ELF -c userspace/lib/mouse.c -o bin/u_mouse_elf.o
#Библиотека оконного менеджера (SYS_WM_IOCTL, utty.h)
$CC $USER_CCFLAGS_ELF -c userspace/lib/utty.c -o bin/u_utty_elf.o
#Библиотека процессов (SYS_PROC, uproc.h)
$CC $USER_CCFLAGS_ELF -c userspace/lib/uproc.c -o bin/u_uproc_elf.o
#ugui - библиотека отрисовки оконного интерфейса (атласы, канвас, виджеты, курсор)
$CC $USER_CCFLAGS_ELF -c userspace/lib/ugui.c -o bin/u_ugui_elf.o
#Общий с ядром шрифт vga-8x8 (font_data.c компилируется и в userspace):
#его использует ugui для текста в канвасе
$CC $USER_CCFLAGS_ELF -c font_data.c -o bin/u_font_data_elf.o

# Тестовые программы
# hello.c
$CC $USER_CCFLAGS -c userspace/examples/hello/hello.c -o bin/u_hello.o
#vfs_test.c
$CC $USER_CCFLAGS -c userspace/examples/vfs_test/vfs_test.c -o bin/u_vfs_test.o
#cat test
$CC $USER_CCFLAGS -c userspace/examples/cat/ucat.c -o bin/u_ucat.o
#kbd test
$CC $USER_CCFLAGS -c userspace/examples/kb_check/kb_check.c -o bin/u_kb_check.o
#memory test
$CC $USER_CCFLAGS -c userspace/examples/allocram/allocram.c -o bin/u_allocram.o
#array test
$CC $USER_CCFLAGS_ELF -c userspace/examples/arr_test/arr_test.c -o bin/u_arr_test.o
#kbd test
$CC $USER_CCFLAGS_ELF -c userspace/examples/scanf_check/scanf_check.c -o bin/u_scanf_check.o
#gpu test
$CC $USER_CCFLAGS_ELF -c userspace/examples/gputest/gputest.c -o bin/u_gputest.o
#mouse test - mtest
$CC $USER_CCFLAGS_ELF -c userspace/examples/mouse_test/mtest.c -o bin/u_mtest.o
#beep
$CC $USER_CCFLAGS_ELF -c userspace/examples/beep/beep.c -o bin/u_beep_elf.o
#sine
$CC $USER_CCFLAGS_ELF -c userspace/examples/sine/sine.c -o bin/u_sine_elf.o


#Утилиты
#Командный процессор sekhmet
#$CC $USER_CCFLAGS -c "userspace/system procs/sekhmet/sekhmet.c" -o bin/u_sekhmet.o
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/sekhmet/sekhmet.c" -o bin/u_sekhmet.o
#horus -> chorus - оконный менеджер: плавающие окна на ugui
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/chorus/chorus.c" -o bin/u_chorus.o
#skelapp - скелет chorus-приложения: окно + виджеты + коллбеки
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/skelapp/skelapp.c" -o bin/u_skelapp.o
#halt
$CC $USER_CCFLAGS -c "userspace/system procs/halt/halt.c" -o bin/u_halt.o
#cat
$CC $USER_CCFLAGS -c "userspace/system procs/cat/cat.c" -o bin/u_cat.o
#ls
$CC $USER_CCFLAGS -c "userspace/system procs/ls/ls.c" -o bin/u_ls.o
#free
$CC $USER_CCFLAGS -c "userspace/system procs/free/free.c" -o bin/u_free.o
#touch
$CC $USER_CCFLAGS -c "userspace/system procs/touch/touch.c" -o bin/u_touch.o
#rm
$CC $USER_CCFLAGS -c "userspace/system procs/rm/rm.c" -o bin/u_rm.o
#mkdir
$CC $USER_CCFLAGS -c "userspace/system procs/mkdir/mkdir.c" -o bin/u_mkdir.o
#rmdir
$CC $USER_CCFLAGS -c "userspace/system procs/rmdir/rmdir.c" -o bin/u_rmdir.o
#setbg
$CC $USER_CCFLAGS -c "userspace/system procs/setbg/setbg.c" -o bin/u_setbg.o
#thoth - исходники удалены из репозитория, блок выключен до возвращения файлов
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/thoth/thoth.c" -o bin/u_thoth.o
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/thoth/platform_sefetos.c" -o bin/u_thoth_platform.o
#lsusb
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/lsusb/lsusb.c" -o bin/u_lsusb.o
#lspci
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/lspci/lspci.c" -o bin/u_lspci.o
#arfetch
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/arfetch/arfetch.c" -o bin/u_arfetch.o
#graphinfo - отчет о видеодрайвере и режимах
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/graphinfo/graphinfo.c" -o bin/u_graphinfo.o
#df
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/df/df.c" -o bin/u_df.o
#arcom
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/arcom/fm_ui.c" -o bin/u_arcom_ui.o
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/arcom/fm_core.c" -o bin/u_arcom_core.o
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/arcom/sefet/fm_sefetos.c" -o bin/u_arcom_ah.o
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/arcom/sefet/main_sefetos.c" -o bin/u_arcom_am.o
#dscr - скринсейвер «Ядерная триада»: векторная карта + пуски/перехват
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/dscr/dscr.c" -o bin/u_dscr.o
#sbconfig - настройка SB16 из Ring 3: карточка драйвера + /config/drivers/sb16.cfg
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/sbconfig/sbconfig.c" -o bin/u_sbconfig.o
#modplay - проигрыватель трекерной музыки
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/modplay/modplay.c" -o bin/u_modplay.o
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/modplay/sefet/mp_sefet.c" -o bin/u_modplay_sefet.o
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/modplay/sefet/main_sefet.c" -o bin/u_modplay_main.o
#login - программа входа в систему (Ring 3): users.cfg/groups.cfg + SHA-256 (ksha256.c) + SYS_LOGIN
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/login/login.c" -o bin/u_login.o
#glogin - графический вариант login: ugui + атласы из /config/wm/config.cfg + SYS_LOGIN
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/glogin/glogin.c" -o bin/u_glogin.o
#mkuserdir - создание /home/<пользователь> по автозапуску boot.cfg после входа
#(SYS_GETUSER + mkdir + chmod 0770 + chown в группу superuser из groups.cfg)
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/mkuserdir/mkuserdir.c" -o bin/u_mkuserdir.o
#wm - оконный менеджер: композитинг + SYS_WM_IOCTL
$CC $USER_CCFLAGS_ELF -c "userspace/system procs/wm/wm.c" -o bin/u_wm.o

# Линк flat-бинарника без ELF-заголовков
# Базовый адрес 0x48000000 - USER_VA_BASE из task.h: выше identity-окна видео
# Geode GX1 (MMIO на 0x40000000, LFB на 0x40800000).
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_hello.o -o bin/hello.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_vfs_test.o -o bin/vfs_test.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_ucat.o -o bin/ucat.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_memory.o bin/u_kb_check.o -o bin/kb_check.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_memory.o bin/u_allocram.o -o bin/allocram.bin
#$LD -m elf_i386 -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_memory.o bin/u_arr_test.o -o bin/arr_test.elf
#Линковка elf-файлов
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_arr_test.o -o bin/arr_test.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_scanf_check.o -o bin/sc_test.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_gputest.o bin/u_ugraph_elf.o -o bin/gputest.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_mouse_elf.o bin/u_mtest.o bin/u_ugraph_elf.o -o bin/mtest.elf

#$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 \
#-e _start bin/u_std.o bin/u_memory.o bin/u_lib.o bin/u_uconfig.o bin/u_sekhmet.o \
#bin/u_uimage.o -o bin/sekhmet.bin
#chorus - оконный менеджер: ustd + память + строки + конфиг + изображения + мышь + ugui + шрифт + utty/uproc
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_uconfig_elf.o bin/u_uimage_elf.o bin/u_mouse_elf.o bin/u_ugui_elf.o bin/u_font_data_elf.o bin/u_utty_elf.o bin/u_uproc_elf.o bin/u_chorus.o -o bin/chorus.elf
#skelapp - скелет chorus-приложения: ustd + память + строки + конфиг + изображения + мышь + ugui + шрифт + utty (utty_wm_active)
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_uconfig_elf.o bin/u_uimage_elf.o bin/u_mouse_elf.o bin/u_ugui_elf.o bin/u_font_data_elf.o bin/u_utty_elf.o bin/u_skelapp.o -o bin/skelapp.elf
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_halt.o -o bin/halt.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_cat.o bin/u_lib.o -o bin/cat.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_ls.o bin/u_lib.o -o bin/ls.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_memory.o bin/u_free.o -o bin/free.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_touch.o -o bin/touch.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_rm.o -o bin/rm.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_mkdir.o -o bin/mkdir.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_rmdir.o -o bin/rmdir.bin
$LD -m elf_i386 --oformat binary -N -T ./userspace/lib/userspace.ld -Ttext 0x48000000 -e _start bin/u_std.o bin/u_lib.o bin/u_memory.o bin/u_uimage.o bin/u_setbg.o -o bin/setbg.bin

$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_uconfig_elf.o bin/u_uimage_elf.o bin/u_sekhmet.o -o bin/sekhmet.elf
#wm - оконный менеджер: ustd + память + строки + конфиг + изображения + графпримитивы + utty/uproc
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_uconfig_elf.o bin/u_uimage_elf.o bin/u_ugraph_elf.o bin/u_utty_elf.o bin/u_uproc_elf.o bin/u_wm.o -o bin/wm.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_thoth.o bin/u_thoth_platform.o -o bin/thoth.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_lib_elf.o bin/u_udevices_elf.o bin/u_lsusb.o -o bin/lsusb.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_udevices_elf.o bin/u_lspci.o -o bin/lspci.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_udevices_elf.o bin/u_uimage_elf.o bin/u_arfetch.o -o bin/arfetch.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_ugraph_elf.o bin/u_graphinfo.o -o bin/graphinfo.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_lib_elf.o bin/u_df.o -o bin/df.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_arcom_ui.o bin/u_arcom_core.o bin/u_arcom_ah.o bin/u_arcom_am.o -o bin/arcom.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_ugraph_elf.o bin/u_dscr.o -o bin/dscr.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_udrv_elf.o bin/u_uaudio_elf.o bin/u_beep_elf.o -o bin/beep.elf
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_udrv_elf.o bin/u_uaudio_elf.o bin/u_sine_elf.o -o bin/sine.elf
#Sound blaster config
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_udrv_elf.o bin/u_sbconfig.o -o bin/sbconfig.elf
#modplay
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_udrv_elf.o bin/u_uaudio_elf.o bin/u_memory_elf.o bin/u_modplay.o bin/u_modplay_sefet.o bin/u_modplay_main.o -o bin/modplay.elf
#login - вход в систему
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_uconfig_elf.o bin/u_ksha256_elf.o bin/u_login.o -o bin/login.elf
#glogin - графический вход: ustd + память + строки + конфиг + изображения + мышь + ugui + шрифт + ksha256
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_uconfig_elf.o bin/u_uimage_elf.o bin/u_mouse_elf.o bin/u_ugui_elf.o bin/u_font_data_elf.o bin/u_ksha256_elf.o bin/u_glogin.o -o bin/glogin.elf
#mkuserdir
$LD $USER_LDFLAGS_ELF bin/u_std_elf.o bin/u_memory_elf.o bin/u_lib_elf.o bin/u_uconfig_elf.o bin/u_mkuserdir.o -o bin/mkuserdir.elf

#clear
#Чистим объектники после линковки
rm -f bin/*.o

# ---- Подготовка содержимого для дискет ----

# ---- FAT-образы (дискеты) ----
create_fat_image() {
    local IMG=$1
    local SIZE=$2
    local BOOT_BIN=$3

    echo -e "${GREEN}Creating FAT12 image: $IMG (${SIZE}K) with $BOOT_BIN${NC}"

    dd if=/dev/zero of="$IMG" bs=1024 count="$SIZE" 2>/dev/null
        if [ "$SIZE" -eq 1440 ]; then
        mkfs.fat -F 12 -f 2 -s 1 -r 224 -R 1 -v "$IMG" 2>/dev/null
    else
                mkfs.fat -F 12 -f 2 -s 2 -r 224 -R 1 -v "$IMG" 2>/dev/null
        fi
    # Копируем файлы в образ
    #Загрузчик stage2
    mcopy -i "$IMG" bin/f12ld.bin ::/F12.LD
    #само ядро
    mcopy -i "$IMG" bin/kernel.bin ::/KERNEL
    #основные драйвера фреймбуффера и файловых систем FAT12 и EXT2
    mcopy -i "$IMG" bin/fb_driver.elf ::/FB_DR.DRV
    mcopy -i "$IMG" bin/block_driver.elf ::/BLOCK.DRV
    mcopy -i "$IMG" bin/usb_driver.elf ::/USB.DRV
    mcopy -i "$IMG" bin/fat12_driver.elf ::/F12_DR.DRV
    mcopy -i "$IMG" bin/ext2_driver.elf ::/EXT2_DR.DRV
    mmd -i "$IMG" ::/ADRV
    mcopy -i "$IMG" bin/kbd_driver.elf ::/ADRV/KBDPS2.DRV
    mcopy -i "$IMG" bin/vesa_fb.elf ::/ADRV/VESA.DRV
    #mcopy -i "$IMG" bin/geodegx.elf ::/ADRV/GEODEGX.DRV
    mcopy -i "$IMG" bin/mouse_driver.elf ::/ADRV/MOUSE.DRV
    #mcopy -i "$IMG" bin/ac97.elf ::/ADRV/AC97.DRV
    #sb16.drv ~23K - на 720K не влезает (как beep/sine), только 1440K;
    #на 720K boot.cfg напечатает "Driver sb16.drv not found" и продолжит
    #if [ "$SIZE" -eq 1440 ]; then
        #mcopy -i "$IMG" bin/sb16.elf ::/ADRV/SB16.DRV
    #fi
    #пользовательские программы
    mmd -i "$IMG" ::/USBIN
    #mcopy -i "$IMG" bin/hello.bin ::/USBIN/
    #mcopy -i "$IMG" bin/vfs_test.bin ::/USBIN/
    #mcopy -i "$IMG" bin/ucat.bin ::/USBIN/
    #mcopy -i "$IMG" bin/kb_check.bin ::/USBIN/
    #mcopy -i "$IMG" bin/allocram.bin ::/USBIN/
    #mcopy -i "$IMG" bin/beep.elf ::/USBIN/BEEP.BIN
    mmd -i "$IMG" ::/BIN
    mcopy -i "$IMG" bin/sekhmet.elf ::/BIN/
    mcopy -i "$IMG" bin/halt.bin ::/BIN/
    #beep.bin/sine.bin - звуковые тесты (boot.cfg: autostart=/bin/beep.bin);
    #на 720K дискету не влезают - только в 1440K
    #if [ "$SIZE" -eq 1440 ]; then
        #mcopy -i "$IMG" bin/beep.bin ::/BIN/BEEP.BIN
        #mcopy -i "$IMG" bin/sine.bin ::/BIN/SINE.BIN
    #fi
    #sbconfig - настройка SB16 (args работают при запуске из kconsole);
    #на 720K может не влезть - как beep/sine, только 1440K
    #if [ "$SIZE" -eq 1440 ]; then
        #mcopy -i "$IMG" bin/sbconfig.bin ::/BIN/SBCONFIG.BIN
    #fi
    #mcopy -i "$IMG" bin/hello.bin ::/BIN/
    mcopy -i "$IMG" bin/cat.bin ::/BIN/
    mcopy -i "$IMG" bin/ls.bin ::/BIN/
    mcopy -i "$IMG" bin/free.bin ::/BIN/
    mcopy -i "$IMG" bin/touch.bin ::/BIN/
    mcopy -i "$IMG" bin/rm.bin ::/BIN/
    mcopy -i "$IMG" bin/mkdir.bin ::/BIN/
    mcopy -i "$IMG" bin/rmdir.bin ::/BIN/
    mcopy -i "$IMG" bin/setbg.bin ::/BIN/
    mcopy -i "$IMG" bin/thoth.elf ::/BIN/
    mcopy -i "$IMG" bin/lsusb.elf ::/BIN/
    mcopy -i "$IMG" bin/lspci.elf ::/BIN/
    mcopy -i "$IMG" bin/arfetch.elf ::/BIN/
    mcopy -i "$IMG" bin/df.elf ::/BIN/
    mcopy -i "$IMG" bin/arcom.elf ::/BIN/
    mcopy -i "$IMG" bin/dscr.elf ::/BIN/
    mcopy -i "$IMG" bin/graphinfo.elf ::/BIN/GRINFO.ELF
    mcopy -i "$IMG" bin/mtest.elf ::/BIN/MTEST.ELF

    mmd -i "$IMG" ::/CONFIG
    mmd -i "$IMG" ::/CONFIG/BOOT
    mmd -i "$IMG" ::/CONFIG/SEKHMET
    mmd -i "$IMG" ::/CONFIG/IMG
    mmd -i "$IMG" ::/CONFIG/LOCALES
    mmd -i "$IMG" ::/CONFIG/DRIVERS

    mcopy -i "$IMG" filesystem/floppies/config/boot/boot.cfg ::/CONFIG/BOOT/BOOT.CFG
    mcopy -i "$IMG" filesystem/floppies/config/sekhmet/config.cfg ::/CONFIG/SEKHMET/CONFIG.CFG
    mcopy -i "$IMG" filesystem/root/config/sekhmet/sekhmet.hlp ::/CONFIG/SEKHMET/SEKHMET.HLP
    mcopy -i "$IMG" filesystem/root/config/locales/en.cfg ::/CONFIG/LOCALES/EN.CFG
    mcopy -i "$IMG" filesystem/root/config/locales/ru.cfg ::/CONFIG/LOCALES/RU.CFG
    #mcopy -i "$IMG" filesystem/root/config/drivers/sb16.cfg ::/CONFIG/DRIVERS/SB16.CFG
    #mcopy -i "$IMG" filesystem/root/config/img/sekhmet.tga ::/CONFIG/IMG/SEKHMET.TGA


    # ---- Перезаписываем загрузочный сектор ----
    dd if="$BOOT_BIN" of="$IMG" conv=notrunc 2>/dev/null

}

#Дискеты могут быть переполнены (бинарники растут) - это не должно ронять сборку
#всего проекта: hdd/usb-образы от дискет не зависят
create_fat_image output/fat12_720.img 720 bin/boot_720.bin \
    || echo -e "${GREEN}ПРЕДУПРЕЖДЕНИЕ: 720K-дискета переполнена, образ неполный${NC}"
create_fat_image output/fat12_1440.img 1440 bin/boot_1440.bin \
    || echo -e "${GREEN}ПРЕДУПРЕЖДЕНИЕ: 1440K-дискета переполнена, образ неполный${NC}"

#rm -rf tmp_fat12

# ---- Подготовка содержимого для HDD (EXT2) ----

sync
sleep 1

# ---- Создание HDD образа (EXT2, MBR-разделы + LBA) ----
# Раскладка образа (всего 128 МБ = 262144 секторов):
#   LBA 0          - MBR: boot_hdd.bin + таблица разделов (пишет mkmbr)
#   LBA 1..63      - hddld.bin (stage2)
#   LBA 64         - первичный раздел 1 (sda1): ext2, корневая ФС
#   LBA 131072     - extended-раздел (тип 0x0F), внутри EBR
#   LBA 131104     - логический диск (sda5): ext2, монтируется как /home
echo -e "${GREEN}Creating HDD image (128M) with EXT2, MBR partitions and LBA...${NC}"
HDD_IMG="output/hdd_ext2.img"
rm -f "$HDD_IMG"
dd if=/dev/zero of="$HDD_IMG" bs=1M count=128 2>/dev/null


# ---- Создание HDD образа для USB ----
USB_IMG="output/usb_image.img"



if [ -f "/opt/homebrew/Cellar/e2fsprogs/1.47.4/sbin/mkfs.ext2" ]; then
    MKFS_EXT2="/opt/homebrew/Cellar/e2fsprogs/1.47.4/sbin/mkfs.ext2"
elif [ -f "/usr/local/sbin/mkfs.ext2" ]; then
    MKFS_EXT2="/usr/local/sbin/mkfs.ext2"
elif command -v mkfs.ext2 &> /dev/null; then
    MKFS_EXT2="$(command -v mkfs.ext2)"
else
    echo "Ошибка: e2fsprogs не найден. Установите: brew install e2fsprogs"
    exit 1
fi

if ! command -v e2cp &> /dev/null; then
    echo "Ошибка: e2tools не найден. Установите: brew install e2tools"
    exit 1
fi

# ============================================================================
# Рекурсивное копирование filesystem/root/ и установка прав
# ============================================================================

# ext2_put_tree <образ> <исходная-директория>
# Заливает всё содержимое исходной директории в корень образа рекурсивно
ext2_put_tree() {
    local IMG=$1 SRC=$2 P
    while IFS= read -r P; do
        P=${P#./}
        if [ -n "$P" ]; then
            e2mkdir "$IMG:/$P" || true
        fi
    done < <( cd "$SRC" && find . -type d | sort )
    while IFS= read -r P; do
        P=${P#./}
        e2cp "$SRC/$P" "$IMG:/$P"
    done < <( cd "$SRC" && find . -type f | sort )
}

# ---- Установка прав/владельцев в ext2-образе (замена tools/fix_ext2_perms.py) ----
# e2tools создаёт файлы с uid/gid запустившего процесса и без битов исполнения,
# Sefet OS проверяет права по i_uid/i_gid/i_mode, поэтому после копирования
# нужно патчить inode'ы образа напрямую (аналог debugfs "sif", но без зависимости
# от debugfs/libss - только dd/od).
#
# Правила задаются путями, без списков имен файлов:
#   каталоги                                -> 0755 root:root
#   /kernel, *.drv в корне и всё в /bin /usbin /adrv -> 0755 root:root
#   остальные файлы (config, музыка и т.д.) -> 0644 root:root
# Новые файлы, добавленные в filesystem/root/ или в /bin, классифицируются
# автоматически

EXT2_ROOT_EXEC="kernel"   # исполняемые файлы, лежащие прямо в корне образа

_ext2_hex() {  # <смещение> <длина> -> hex-строка байт образа
    dd if="$EXT2_IMG" bs=1 skip="$1" count="$2" 2>/dev/null | od -An -v -tx1 | tr -d ' \n'
}

_ext2_le() {  # <hex little-endian (4 или 8 цифр)> -> число
    local h=$1 rev="" i
    if [ ${#h} -ne 4 ] && [ ${#h} -ne 8 ]; then
        echo 0
        return
    fi
    for (( i=${#h}-2; i>=0; i-=2 )); do
        rev="$rev${h:$i:2}"
    done
    echo $(( 0x$rev ))
}

_ext2_open() {  # <образ>: читает superblock и таблицы inode
    EXT2_IMG=$1
    local sb blocks bpg gdboff t g magic
    sb=$(_ext2_hex 1024 1024)
    magic=$(_ext2_le "${sb:112:4}")                       # s_magic @56
    if [ "$magic" -ne 61267 ]; then                       # 61267 = 0xEF53
        echo "Ошибка: $EXT2_IMG не является образом ext2" >&2
        exit 1
    fi
    EXT2_BS=$(( 1024 << $(_ext2_le "${sb:48:4}") ))       # s_log_block_size @24
    EXT2_ISIZE=$(_ext2_le "${sb:176:4}")                  # s_inode_size @88
    if [ "$EXT2_ISIZE" -eq 0 ]; then EXT2_ISIZE=128; fi
    EXT2_IPG=$(_ext2_le "${sb:80:4}")                     # s_inodes_per_group @40
    if [ "$EXT2_IPG" -eq 0 ]; then
        echo "Ошибка: некорректный superblock в $EXT2_IMG" >&2
        exit 1
    fi
    blocks=$(_ext2_le "${sb:8:4}")                        # s_blocks_count @4
    bpg=$(_ext2_le "${sb:64:4}")                          # s_blocks_per_group @32
    if [ "$bpg" -eq 0 ]; then bpg=8192; fi
    EXT2_NGROUPS=$(( (blocks + bpg - 1) / bpg ))
    if [ "$EXT2_BS" -eq 1024 ]; then gdboff=$(( EXT2_BS * 2 )); else gdboff=$EXT2_BS; fi
    EXT2_TABLES=""
    for (( g=0; g<EXT2_NGROUPS; g++ )); do
        t=$(_ext2_le "$(_ext2_hex $(( gdboff + g*32 + 8 )) 4)")   # bg_inode_table
        EXT2_TABLES="$EXT2_TABLES $(( t * EXT2_BS ))"
    done
}

_ext2_inode_off() {  # <номер inode> -> смещение в образе (0 = вне диапазона)
    local grp=$(( ( $1 - 1 ) / EXT2_IPG ))
    local idx=$(( ( $1 - 1 ) % EXT2_IPG ))
    local n=0 tbl
    for tbl in $EXT2_TABLES; do
        if [ "$n" -eq "$grp" ]; then
            echo $(( tbl + idx * EXT2_ISIZE ))
            return
        fi
        n=$(( n + 1 ))
    done
    echo 0
}

_ext2_set_perm() {  # <inode> <mode-с-типом> <uid> <gid>
    local off m u g
    off=$(_ext2_inode_off "$1")
    if [ "$off" -eq 0 ]; then return; fi
    m=$(printf '%02x%02x' $(( $2 & 255 )) $(( ($2 >> 8) & 255 )))
    u=$(printf '%02x%02x' $(( $3 & 255 )) $(( ($3 >> 8) & 255 )))
    g=$(printf '%02x%02x' $(( $4 & 255 )) $(( ($4 >> 8) & 255 )))
    # i_mode(@0) + i_uid(@2) одной записью, i_gid(@24) - второй
    printf "\\x${m:0:2}\\x${m:2:2}\\x${u:0:2}\\x${u:2:2}" \
        | dd of="$EXT2_IMG" bs=1 seek="$off" conv=notrunc 2>/dev/null
    printf "\\x${g:0:2}\\x${g:2:2}" \
        | dd of="$EXT2_IMG" bs=1 seek=$(( off + 24 )) conv=notrunc 2>/dev/null
    EXT2_FIXED=$(( EXT2_FIXED + 1 ))
}

_ext2_walk() {  # <inode каталога> <путь в образе ("" для корня)>
    local dirino=$1 path=$2
    local ino_hex blk_i blk hex off_b rec ino nlen name_hex name i child mode exe X
    ino_hex=$(_ext2_hex $(_ext2_inode_off "$dirino") $EXT2_ISIZE)
    for (( blk_i=0; blk_i<12; blk_i++ )); do
        blk=$(_ext2_le "${ino_hex:$((80 + blk_i*8)):8}")   # i_block[blk_i] @40
        if [ "$blk" -eq 0 ]; then break; fi
        hex=$(_ext2_hex $(( blk * EXT2_BS )) $EXT2_BS)
        if [ ${#hex} -ne $(( EXT2_BS * 2 )) ]; then break; fi
        off_b=0
        while [ $off_b -lt $EXT2_BS ]; do
            rec=$(_ext2_le "${hex:$((off_b*2+8)):4}")      # rec_len @байт 4
            if [ "$rec" -lt 8 ]; then break; fi
            ino=$(_ext2_le "${hex:$((off_b*2)):8}")        # inode записи @байт 0
            nlen=$(( 0x${hex:$((off_b*2+12)):2} ))         # name_len @байт 6
            if [ "$ino" -ne 0 ] && [ "$nlen" -gt 0 ]; then
                name=""
                name_hex=${hex:$((off_b*2+16)):$((nlen*2))}   # имя @байт 8
                for (( i=0; i<nlen; i++ )); do
                    name="$name$(printf "\\x${name_hex:$((i*2)):2}")"
                done
                if [ "$name" != "." ] && [ "$name" != ".." ]; then
                    mode=$(_ext2_le "$(_ext2_hex $(_ext2_inode_off "$ino") 2)")   # i_mode
                    child="$path/$name"
                    case $(( mode & 61440 )) in                # 61440 = 0xF000 (тип)
                        16384)                                  # каталог
                            _ext2_set_perm "$ino" 16877 0 0     # 0x41ED = drwxr-xr-x
                            _ext2_walk "$ino" "$child"
                            ;;
                        32768)                                  # обычный файл
                            exe=0
                            if [ "$path" = "/bin" ] || [ "$path" = "/usbin" ] || [ "$path" = "/adrv" ]; then
                                exe=1
                            fi
                            if [ -z "$path" ]; then
                                for X in $EXT2_ROOT_EXEC; do
                                    if [ "$name" = "$X" ]; then exe=1; fi
                                done
                                case "$name" in
                                    *.drv) exe=1 ;;
                                esac
                            fi
                            if [ "$exe" -eq 1 ]; then
                                _ext2_set_perm "$ino" 33261 0 0 # 0x81ED = rwxr-xr-x
                            else
                                _ext2_set_perm "$ino" 33188 0 0 # 0x81A4 = rw-r--r--
                            fi
                            ;;
                    esac
                fi
            fi
            off_b=$(( off_b + rec ))
        done
    done
}

ext2_fix_perms() {  # <образ>
    EXT2_FIXED=0
    _ext2_open "$1"
    _ext2_set_perm 2 16877 0 0     # корень образа
    _ext2_walk 2 ""
    echo "ext2_fix_perms: обновлено inode: $EXT2_FIXED"
}

# ============================================================================
# Таблица разделов MBR + EBR
# ============================================================================

# mbr_put_entry <образ> <смещение-в-байтах> <тип-hex> <start-lba> <count-lba>
# Печатает и пишет 16-байтовую запись раздела:
# boot-флаг 00, CHS начала fe ff ff, тип, CHS конца fe ff ff, LBA-старт LE32, количество LE32.
# CHS-поля при LBA-адресации (которую использует Sefet OS и e2tools)
# не участвуют, заполняются константой.
mbr_put_entry() {
    local img=$1 off=$2 t=$3 s c
    s=$(printf '%08x' "$4")
    c=$(printf '%08x' "$5")
    printf "\\x00\\xfe\\xff\\xff\\x$t\\xfe\\xff\\xff\\x${s:6:2}\\x${s:4:2}\\x${s:2:2}\\x${s:0:2}\\x${c:6:2}\\x${c:4:2}\\x${c:2:2}\\x${c:0:2}" \
        | dd of="$img" bs=1 seek="$off" conv=notrunc 2>/dev/null
}

# mkmbr <образ> <root_start> <root_count> <ext_start> <logical_rel> <logical_count>
# MBR (сектор 0):
# запись 1 - первичный раздел (корневая ext2),
# запись 2 - extended-контейнер (0x0F),
# записи 3/4 - нули;
# Код загрузчика (байты 0..445) не трогается. Extended покрывает EBR + отступ + логический диск.
# EBR (первый сектор extended): запись 0 - логический диск со стартом
# относительно этого EBR, запись 1 пустая (следующих логических дисков нет).
mkmbr() {
    local img=$1 ext_start=$4 logical_rel=$5 logical_count=$6
    mbr_put_entry "$img" 446 83 "$2" "$3"
    mbr_put_entry "$img" 462 0f "$ext_start" $(( logical_rel + logical_count ))
    dd if=/dev/zero of="$img" bs=1 seek=478 count=32 conv=notrunc 2>/dev/null
    printf '\x55\xaa' | dd of="$img" bs=1 seek=510 conv=notrunc 2>/dev/null
    mbr_put_entry "$img" $(( ext_start * 512 + 446 )) 83 "$logical_rel" "$logical_count"
    printf '\x55\xaa' | dd of="$img" bs=1 seek=$(( ext_start * 512 + 510 )) conv=notrunc 2>/dev/null
}

rm -f "$HDD_IMG"
rm -f "$USB_IMG"
rm -f tmp_ext2.img
#rm -f usb_ext2.img
dd if=/dev/zero of=tmp_ext2.img bs=512 count=131008 2>/dev/null
$MKFS_EXT2 -T small -b 1024 -I 128 -O ^filetype,^dir_index,^ext_attr -F tmp_ext2.img
#cp tmp_ext2.img usb_ext2.img


#EXT_SIZE=65536
EXT2_START_LBA=64

# ---- Геометрия разделов HDD-образа ----
ROOT_PART_START=$EXT2_START_LBA                        # sda1: корневая ext2
ROOT_PART_SECTORS=131008                               # ~64 МБ
EXT_START_LBA=131072                                   # extended (0x0F), в нём EBR
HOME_REL_START=32                                      # отступ EBR до логического диска
HOME_START_LBA=$(( EXT_START_LBA + HOME_REL_START ))   # sda5: /home
HOME_PART_SECTORS=131008                               # ~64 МБ

e2cp bin/kernel.bin tmp_ext2.img:/kernel
e2cp bin/fb_driver.elf tmp_ext2.img:/fb_dr.drv
e2cp bin/block_driver.elf tmp_ext2.img:/block.drv
e2cp bin/usb_driver.elf tmp_ext2.img:/usb.drv
e2cp bin/fat12_driver.elf tmp_ext2.img:/f12_dr.drv
e2cp bin/ext2_driver.elf tmp_ext2.img:/ext2_dr.drv

e2mkdir tmp_ext2.img:/adrv
e2cp bin/kbd_driver.elf tmp_ext2.img:/adrv/kbdps2.drv
e2cp bin/usb_driver.elf tmp_ext2.img:/adrv/usb.drv
e2cp bin/vesa_fb.elf tmp_ext2.img:/adrv/vesa.drv
e2cp bin/geodegx.elf tmp_ext2.img:/adrv/geodegx.drv
e2cp bin/mouse_driver.elf tmp_ext2.img:/adrv/mouse.drv
e2cp bin/ac97.elf tmp_ext2.img:/adrv/ac97.drv
e2cp bin/sb16.elf tmp_ext2.img:/adrv/sb16.drv
e2cp bin/login.elf tmp_ext2.img:/bin/login.elf
e2cp bin/glogin.elf tmp_ext2.img:/bin/glogin.elf
e2cp bin/mkuserdir.elf tmp_ext2.img:/bin/mkuserdir.elf

e2mkdir tmp_ext2.img:/usbin
e2mkdir tmp_ext2.img:/bin
# Точка монтирования второго логического диска (sda5 -> /home):
e2mkdir tmp_ext2.img:/home

#e2cp bin/hello.bin tmp_ext2.img:/usbin/hello.bin
e2cp bin/kb_check.bin tmp_ext2.img:/usbin/kb_check.bin
#e2cp bin/vfs_test.bin tmp_ext2.img:/usbin/vfs_test.bin
#e2cp bin/allocram.bin tmp_ext2.img:/usbin/allocram.bin
#e2cp bin/ucat.bin tmp_ext2.img:/usbin/ucat.bin
e2cp bin/arr_test.elf tmp_ext2.img:/usbin/arr_test.elf
e2cp bin/sc_test.elf tmp_ext2.img:/usbin/sc_test.elf
e2cp bin/gputest.elf tmp_ext2.img:/usbin/gputest.elf
e2cp bin/mtest.elf tmp_ext2.img:/usbin/mtest.elf
e2cp bin/beep.elf tmp_ext2.img:/usbin/beep.elf
e2cp bin/sine.elf tmp_ext2.img:/usbin/sine.elf
e2cp bin/skelapp.elf tmp_ext2.img:/usbin/skelapp.elf

e2cp bin/sekhmet.elf tmp_ext2.img:/bin/sekhmet.elf
e2cp bin/halt.bin tmp_ext2.img:/bin/halt.bin
e2cp bin/hello.bin tmp_ext2.img:/bin/hello.bin
e2cp bin/chorus.elf tmp_ext2.img:/bin/chorus.elf
e2cp bin/cat.bin tmp_ext2.img:/bin/cat.bin
e2cp bin/ls.bin tmp_ext2.img:/bin/ls.bin
e2cp bin/free.bin tmp_ext2.img:/bin/free.bin
e2cp bin/touch.bin tmp_ext2.img:/bin/touch.bin
e2cp bin/rm.bin tmp_ext2.img:/bin/rm.bin
e2cp bin/mkdir.bin tmp_ext2.img:/bin/mkdir.bin
e2cp bin/rmdir.bin tmp_ext2.img:/bin/rmdir.bin
e2cp bin/setbg.bin tmp_ext2.img:/bin/setbg.bin
e2cp bin/thoth.elf tmp_ext2.img:/bin/thoth.elf
e2cp bin/lsusb.elf tmp_ext2.img:/bin/lsusb.elf
e2cp bin/lspci.elf tmp_ext2.img:/bin/lspci.elf
e2cp bin/arfetch.elf tmp_ext2.img:/bin/arfetch.elf
e2cp bin/df.elf tmp_ext2.img:/bin/df.elf
e2cp bin/arcom.elf tmp_ext2.img:/bin/arcom.elf
e2cp bin/dscr.elf tmp_ext2.img:/bin/dscr.elf
e2cp bin/graphinfo.elf tmp_ext2.img:/bin/grinfo.elf
e2cp bin/sbconfig.elf tmp_ext2.img:/bin/sbconfig.elf
e2cp bin/modplay.elf tmp_ext2.img:/bin/modplay.elf
e2cp bin/wm.elf tmp_ext2.img:/bin/wm.elf


# ---- Заливаем всё содержимое filesystem/ рекурсивно ----
# Файлы и папки добавляются в образ копированием в filesystem/root/
ext2_put_tree tmp_ext2.img "filesystem/root"

# ---- Права/владельцы для всего содержимого образа ----
# каталоги и исполняемые файлы -> 0755 root:root, данные -> 0644 root:root
ext2_fix_perms tmp_ext2.img

# ---- Домашний раздел (sda5, /home) ----
# Тот же размер, что и у корневого раздела;
#конфиг автомонтирования /config/boot/amount.cfg уже лежит в корневой ФС (filesystem/root/)
rm -f tmp_home.img
dd if=/dev/zero of=tmp_home.img bs=512 count=$HOME_PART_SECTORS 2>/dev/null
$MKFS_EXT2 -T small -b 1024 -I 128 -O ^filetype,^dir_index,^ext_attr -F tmp_home.img

# Заливаем содержимое filesystem/home/ рекурсивно и ставим права:
# каталоги 0755 root:root, файлы (песни и т.д.) 0644 root:root
ext2_put_tree tmp_home.img "filesystem/home"
ext2_fix_perms tmp_home.img

# ---- Запись загрузчиков в HDD ----
dd if=bin/boot_hdd.bin of="$HDD_IMG" conv=notrunc
dd if=bin/hddld.bin of="$HDD_IMG" bs=512 seek=1 conv=notrunc
# ---- Таблица разделов MBR + EBR (sda1 = корень, sda5 = /home) ----
# Пишется поверх загрузчика: mkmbr трогает только байты 446..511 сектора 0
# и EBR-сектор, код boot_hdd.bin остаётся целым
mkmbr "$HDD_IMG" $ROOT_PART_START $ROOT_PART_SECTORS $EXT_START_LBA $HOME_REL_START $HOME_PART_SECTORS
dd if=tmp_ext2.img of="$HDD_IMG" bs=512 seek=$EXT2_START_LBA conv=notrunc
dd if=tmp_home.img of="$HDD_IMG" bs=512 seek=$HOME_START_LBA conv=notrunc

# ---- Паддинг образа до целого цилиндра (16 головок x 63 сектора = 1008) ----

HDD_BYTES=$(stat -f%z "$HDD_IMG" 2>/dev/null || stat -c%s "$HDD_IMG")
HDD_SECTORS=$(( (HDD_BYTES + 511) / 512 ))
HDD_PAD=$(( (1008 - HDD_SECTORS % 1008) % 1008 ))
if [ "$HDD_PAD" -ne 0 ]; then
    dd if=/dev/zero of="$HDD_IMG" bs=512 seek="$HDD_SECTORS" count="$HDD_PAD" conv=notrunc 2>/dev/null
    echo -e "${GREEN}HDD образ дополнен до целого цилиндра: +${HDD_PAD} секторов (${HDD_SECTORS} -> $(( HDD_SECTORS + HDD_PAD )))${NC}"
fi

cp output/hdd_ext2.img output/usbimage.img
cp output/fat12_1440.img output/fat12_1440_usb.img
#mcopy -o -i output/fat12_1440_usb.img filesystem/root/config/boot/boot.cfg ::/CONFIG/BOOT/BOOT.CFG
#dd if=/dev/zero of=output/usbimage.img bs=1M count=16

#rm -rf tmp_hdd
rm tmp_ext2.img tmp_home.img
rm -f bin/*.bin


echo -e "${GREEN}Все образы собраны в output/${NC}"

#objdump -D bin/fb_driver.elf | head -80
#objdump -R bin/fb_driver.elf

# ---- Запуск QEMU с дискетой или hdd ----
#qemu-system-i386 -drive file=output/fat12_720.img,format=raw,if=floppy -vga std -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9
#qemu-system-i386 -drive file=output/fat12_1440.img,format=raw,if=floppy -vga std -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9
qemu-system-i386 -drive file=output/hdd_ext2.img,format=raw,if=ide -audiodev coreaudio,id=snd0 -device AC97,audiodev=snd0 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9

#Sound blaster
#qemu-system-i386 -drive file=output/hdd_ext2.img,format=raw,if=ide -audiodev coreaudio,id=snd0 -device sb16,audiodev=snd0 -machine pcspk-audiodev=snd0 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9
#qemu-system-i386 -drive file=output/hdd_ext2.img,format=raw,if=ide -audiodev coreaudio,id=snd0,out.frequency=44100,out.channels=2,out.format=s16 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9 -d guest_errors,unimp


#USB FLOPPY drive
#qemu-system-i386 -boot order=a -drive file=output/fat12_1440.img,format=raw,if=floppy -device piix3-usb-uhci -drive id=usbdisk,file=output/fat12_1440_usb.img,if=none,format=raw -device usb-storage,drive=usbdisk -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9

#USB hard drive UHCI on image
#qemu-system-i386 -device piix3-usb-uhci -drive id=usbdisk,file=output/usbimage.img,if=none,format=raw -device usb-storage,drive=usbdisk,bootindex=1 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9

#EHCI USB
#qemu-system-i386 -M pc -drive if=none,id=usbstick,format=raw,file=output/usbimage.img -device usb-ehci,id=ehci -device usb-storage,bus=ehci.0,drive=usbstick,port=1 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9

#EHCI-UHCI USB -- не запускается
#qemu-system-i386 -M pc -readconfig docs/config/ich9-ehci-uhci.cfg -drive if=none,id=usbstick,format=raw,file=output/usbimage.img -device usb-storage,bus=ehci.0,drive=usbstick -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9


#qemu-system-i386 -device piix3-usb-uhci -drive id=usbdisk,file=output/usbimage.img,if=none,format=raw -device usb-storage,drive=usbdisk,bootindex=1 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9
#sudo qemu-system-i386 -device piix3-usb-uhci -drive id=usbdisk,file=/dev/rdisk4,if=none,format=raw -device usb-storage,drive=usbdisk,bootindex=1 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9
#sudo qemu-system-i386 -device ich9-usb-ehci1,id=ehci -drive id=usbdisk,file=/dev/rdisk4,if=none,format=raw -device usb-storage,bus=ehci.0,drive=usbdisk,bootindex=1 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9
#sudo qemu-system-i386 -device qemu-xhci,id=xhci -drive id=usbdisk,file=/dev/rdisk4,if=none,format=raw -device usb-storage,bus=xhci.0,drive=usbdisk,bootindex=1 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9

#QEMU with kbd & uhci devs
#qemu-system-i386 -device piix3-usb-uhci -device usb-kbd -drive id=usbdisk,file=output/hdd_ext2.img,if=none,format=raw -device usb-storage,drive=usbdisk -vga std -m 1536 -debugcon stdio  -global isa-debugcon.iobase=0xe9

#QEMU 2 storage UHCI
#qemu-system-i386 -device piix3-usb-uhci -drive id=d1,file=output/hdd_ext2.img,if=none,format=raw -drive id=d2,file=output/fat12_1440_usb.img,if=none,format=raw -device usb-storage,drive=d1 -device usb-storage,drive=d2 -vga std -m 1536 -debugcon stdio -global isa-debugcon.iobase=0xe9

#QEMU virtual EHCI hub with flash device & usb-bot
#sudo qemu-system-i386 -device ich9-usb-ehci1,id=ehci -drive id=usbdisk,file=/dev/rdisk4,if=none,format=raw -device usb-bot,bus=ehci.0,id=bot1 -device scsi-hd,bus=bot1.0,drive=usbdisk,bootindex=1 -vga std -m 1536 -display cocoa -debugcon stdio -global isa-debugcon.iobase=0xe9

#qemu EHCI
#qemu-system-i386 -M pc -device usb-ehci,id=ehci -drive id=d1,file=output/hdd_ext2.img,if=none,format=raw -device usb-storage,bus=ehci.0,drive=d1 -vga std -m 1536 -debugcon stdio -global isa-debugcon.iobase=0xe9

#file bin/kernel.elf
#target symbols add bin/kernel.elf
#gdb-remote 1234
#breakpoint set --name idle_loop
#/opt/homebrew/opt/binutils/bin/greadelf -S bin/fat12_driver.elf
