# Загрузчик (stage1 + stage2, boot_info)

Загрузка SefetOS — цепочка BIOS → stage1 (MBR) → stage2 → ядро.
Stage2 — основная логика: он умеет читать ФС, инициализировать VBE,
грузить ядро и пять обязательных драйверов-модулей, собирать и передавать
ядру структуру `boot_info_t`.

## Файлы

| Файл | Роль |
|---|---|
| `boot_720.asm` | stage1 для дискет 5.25" 720К (FAT12) |
| `boot_1440.asm` | stage1 для дискет 3.5" 1.44М (FAT12) |
| `boot_hdd.asm` | stage1 для IDE-диска с ext2 |
| `f12ld.asm` | stage2 для FAT12 (`include/fat12_*.inc`, `fdc_pio.inc`) |
| `hddld.asm` | stage2 для ext2 (`include/ext2_*.inc`, `ext2disk.inc`) |
| `bootinfo.c` | зеркальные на C константы/парсеры `boot_info_t` (ядро) |
| `include/bootinfo.inc` | смещения полей `boot_info_t` для asm |
| `include/bootinfo_builder.inc` | build_fs_info / build_modules_info / build_boot_info |
| `include/vbe.inc`, `graphics.inc` | перечисление VBE-режимов, установка 1024x768, таблица режимов |
| `include/a20.inc`, `gdt.inc`, `e820.inc` | A20, GDT/TSS, карта памяти E820 |

## Схема передачи данных (пример f12ld)

```
FAT12
 |
 |-- fat12_load_file()
 |
 +--> KERNEL        0x20000..
 |
 +--> FB_DR.DRV     следующий свободный сегмент
 +--> BLOCK.DRV / USB.DRV / F12_DR.DRV / EXT2_DR.DRV

build_fs_info()      -> filesystem_info_t (BPB: block size, blocks per group, ...)
build_modules_info() -> module_info_t[]:
      start = сегмент<<4
      size  = байт
      type  = MODULE_TYPE_DRIVER / MODULE_BLOCKDEVICE_DRIVER /
              MODULE_USB_DRIVER / MODULE_TYPE_FILESYSTEM
      name  = "FB_DR.DRV" ...
build_boot_info()    -> boot_info_t:
      fs --------> filesystem_info_t
      modules ---> module_info_t[] (BOOT_MODULE_COUNT = 48 слотов)
      + framebuffer (LFB, pitch, width, height, bpp)
      + e820, cmdline, loader_name, vbe-таблица режимов
```

Модули идут строго в порядке индексов, на который рассчитано ядро
(`use_drivers.c :: drivers_init()`):

| Индекс | Модуль | Файл в образе |
|---|---|---|
| 0 | fb_driver | `/fb_dr.drv` (FAT12: `/FB_DR.DRV`) |
| 1 | block_driver | `/block.drv` (FAT12: `/BLOCK.DRV`) |
| 2 | usb_driver | `/usb.drv` (FAT12: `/USB.DRV`) |
| 3 | fat12_driver | `/f12_dr.drv` (FAT12: `/F12_DR.DRV`) |
| 4 | ext2_driver | `/ext2_dr.drv` (FAT12: `/EXT2_DR.DRV`) |

## Что делает stage2

Общие шаги (обе версии):

- настраивает окружение реального режима (сегменты, стек 0xFFF0);
- сохраняет номер загрузочного диска (DL);
- включает линию A20 (`a20_init`/`a20_enable`) — до дискового I/O;
- инициализирует VBE (`vbe_init`): перечисление режимов, выбор LFB-режима
  1024x768, сборка таблицы режимов (`vbe.inc` → bootinfo: заголовок
  `vbe_table_hdr_t` + записи `vbe_mode_rec_t` — из неё потом питаются
  vesa_fb/geodegx);
- читает ядро в верхнюю память и пять модулей-драйверов с диска;
- заполняет `filesystem_info_t` (BPB для FAT12 / геометрия ext2);
- собирает `boot_info_t` (смещения — `include/bootinfo.inc`,
  сборщики — `include/bootinfo_builder.inc`);
- настраивает GDT (и TSS), переключается в Protected Mode;
- передаёт управление ядру: `jmp 0x08:0x100000`.

Особенности FAT12-варианта (`f12ld.asm` + `fdc_pio.inc`):

- BIOS int 13h на Geode-машинах (TA-NC529/CS5530) зависает в ожидании
  IRQ6 — все чтения stage2 идут мимо BIOS, собственным поллинговым
  FDC-драйвером (`fdc_drv_init`, разбор BPB — `bpb_init`);
- прогресс чтения печатается отладочными символами (`debug.inc`).

Особенности ext2-варианта (`hddld.asm` + `ext2_*.inc`):

- чтение ядра/модулей по inode-цепочкам ext2 (группы, косвенные блоки);
- LBA-доступ через INT 13h Extensions (LBA);
- отладочный вывод в COM-порт (`ext2debug.inc`).

## Передача параметров ядру

Перед прыжком регистры несут framebuffer-параметры (дублируют
`boot_info->framebuffer` для самых ранних стадий ядра):

- EDI = framebuffer address
- ESI = framebuffer pitch
- EDX = bytes per pixel

Ядро (`kernel.c`) читает `boot_info` по адресу из EBX, повторно
инициализирует GDT под новые параметры, маркирует память LFB и запускает
`drivers_init()` — см. [../README.md](../README.md) (индекс) и
[../block_driver/README.md](../block_driver/README.md) (порядок модулей).
