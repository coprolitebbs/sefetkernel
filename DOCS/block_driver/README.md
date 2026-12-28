# Драйвер блочных устройств (ATA PIO + Дискета + USB)

Блочный драйвер — фундамент дисковой подсистемы SefetOS. Драйвер:

- обнаруживает ATA-диски на первичном и вторичном каналах IDE-контроллера,

- обнаруживает дискеты-приводы по CMOS и обслуживает блочное устройство
  "Дискета" (`fd0`/`fd1`) через собственный FDC-транспорт (IRQ6 + DMA ch2),
  учитывая формат носителя — 360K/720K/1.2M/1.44M/2.88M,

- читает/пишет секторы в режиме PIO с адресацией LBA28,

- ведёт реестр устройств (`sda`, `sdb`, `fd0`, `fd1`, `usb0`, `fdu0`, ...),

- предоставляет **единый block-API**, через который работают драйверы
  файловых систем (ext2, FAT12) и через который USB-драйвер регистрирует
  свои накопители (USB flash stick становится "ещё одним диском", а
  USB-дискета — "Дискетой" `fduN`, неотличимой для ФС от fd0).

Исходники: `drivers/block_driver/` (`block_driver.c`, `block_fdc.c`,
`block_floppy.c`, `block_start.asm`, `include/block_driver.h`,
`include/block_fdc.h`).

## Схема работы

```
                ЯДРО (use_drivers.c)                     Клиенты block-API
              load_driver_elf(module[1])               ┌────────────────────┐
                       │                               │ ext2_driver        │
                       v                               │ fat12_driver       │
             block_driver_api_t *blockdevice           │ usb_driver (MSC)   │
                       │                               └─────────┬──────────┘
                       │  block->read(id, lba, n, buf)           │
                       │  block->write(id, lba, n, buf)          │
                       v                                         v
        ┌──────────────────────────────────────────────────────────────────┐
        │  РЕЕСТР УСТРОЙСТВ  block_dev_entry_t devices[16]                 │
        │  ┌──────┬──────────────┬───────────┬───────────────────────────┐ │
        │  │ id=0 │ "sda"        │ ATA PIO   │ read_fn=ata_read_wrap     │ │
        │  │ id=1 │ "sdb"        │ ATA PIO   │ priv = ata_priv_t         │ │
        │  │ id=2 │ "fd0"        │ FDC/DMA   │ read_fn=floppy_read_wrap  │ │
        │  │ id=3 │ "usb0"       │ USB MSC   │ read_fn из USB-драйвера   │ │
        │  │ id=4 │ "fdu0"       │ USB MSC   │ USB-дискета (как fd0)     │ │
        │  └──────┴──────────────┴───────────┴───────────────────────────┘ │
        └──────────────────────────────┬───────────────────────────────────┘
                                       │ dispatch по id
                       ┌───────────────┴────────────────┐
                       v                                v
              ata_read_wrap()                    usb_msc_read_wrap()
              (priv = {base, slave})             (priv = usb_msc_dev_t)
                       │                                │
                       v                                v
             ATA PIO порты 0x1F0/0x170         USB BOT: CBW/CSW по bulk-EP
                       +
              floppy_read_wrap()
              (priv = floppy_priv_t)
                       │
                       v
             FDC 0x3F0..0x3F7 + DMA ch2 (IRQ6)
```

Ключевая идея: block-драйвер — это не только сам ATA. Его функция
`register_device()` позволяет **чужому** драйверу (USB) добавить устройство
со своими функциями чтения/записи. Дальше все потребители работают
одинаково — по числовому `dev_id`, не зная, диск это или флешка.

## Обнаружение дисков

`block_init()` последовательно опрашивает четыре позиции IDE:

```
 ata_probe(0x1F0, 0);  // primary master
 ata_probe(0x1F0, 1);  // primary slave
 ata_probe(0x170, 0);  // secondary master
 ata_probe(0x170, 1);  // secondary slave
```

Каждый `ata_probe()` выполняет команду `IDENTIFY DEVICE` (0xEC):

1. Если канал "залип" (BSY держится) — программный сброс `ata_soft_reset()`
   через control-порт (0x3F6 / 0x376): SRST=1 → пауза → SRST=0.
2. Если от предыдущей команды остался непрочитанный DRQ — буфер вычитывается
   (256 `inw`), чтобы не сбить состояние контроллера.
3. Выбор устройства (0xA0/0xB0 на порт 0x1F6), обнуление регистров, команда 0xEC.
4. Если `status == 0x00/0xFF` — диска нет. Если LBA Mid/High != 0 — это ATAPI
   (CD-ROM), драйвер такие устройства не обслуживает.
5. Ожидание DRQ, чтение 256 слов identify-данных.

Из identify берётся ёмкость:

- слова 60/61 — число секторов LBA28 (основной источник);
- если 0 — слова 100/101 (LBA48, «только для информации»: чтение всё равно
  идёт через LBA28).

Устройству присваивается имя `sd`  буква (`sda`, `sdb`, ... по счётчику
найденных дисков) и оно заносится в реестр.

## Разделы (MBR/EBR)

Сразу после ATA-проб `block_init()` сканирует MBR каждого найденного диска
(`block_scan_partitions`) и регистрирует разделы как **дочерние блочные
устройства**:

- первичные разделы — `sda1`..`sda4` (по номеру записи в MBR);
- extended-контейнер (типы 0x05/0x0F/0x85) разворачивается в цепочку EBR —
  логические диски `sda5`.. нумеруются с 5 (DOS-традиция, как в Linux);
- имена с цифрой на конце получают разделитель `p`: у `usb0` разделы —
  `usb0p1`, `usb0p5`;
- устройство-раздел несёт флаг `BLK_PARTITION`, `partition_offset` (старт
  LBA на диске-родителе) и читает/пишет через обёртки
  `part_read_wrap/part_write_wrap`, прибавляющие оффсет к LBA;
- диск без таблицы разделов (сигнатура 55AA отсутствует) — не ошибка:
  корневая ФС обычно лежит на голом диске со смещением, её находит
  ext2-скан;
- дискеты (fd0/fd1/fdu0) не сканируются: у FAT12-загрузочного сектора та
  же сигнатура 55AA, а байты 446+ — код загрузчика, парсить их как записи
  разделов нельзя;
- граница фиксируется до скана: отбраковывается только раздел, чей старт
  за объявленной ёмкостью диска (случай, когда образ пересоздали больше,
  а диск в конфигурации машины остался старым); EBR за ёмкостью
  останавливает цепочку, до 32 звеньев.

Автомонтирование разделов и дополнительных дисков в VFS делает ядро
(`use_drivers.c :: automount_filesystems`) по конфигу
`/config/boot/amount.cfg`: секции `{mount_N}` с ключами `device=`
(`(diskN,partitionM)` — портативная ссылка, не привязанная к шине, или
прямое имя `sda5`/`usb0p1`), `path=` (точка монтирования) и `fs=`
(имя ФС-драйвера). Так, например, `device=(disk0,partition5)` +
`path=/home` поднимает второй логический диск загрузочного носителя.

## Блочное устройство «Дискета» (fd0/fd1)

Реализовано в `block_fdc.c` (транспорт) + `block_floppy.c` (устройство).
Транспорт повторяет отлаженный FDC-путь fat12_driver (IRQ6 + DMA ch2,
SPECIFY/SEEK/READ DATA/WRITE DATA), но:

- обслуживает диск 0 и 1 (DOR-выбор привода, биты привода в командах);

- выставляет data rate в CCR (0x3F7) под фактический формат носителя:
  250 kbps (720K/360K), 500 kbps (1.2M/1.44M), 1 Mbps (2.88M).
  Дискета 720K в приводе 1.44M без этого читалась бы с ошибками.

Детект и геометрия:

1. `floppy_register_drivers()` читает CMOS-байт 0x10 (порт 0x70/0x71):
   ниббла на привод — 1=360K 5.25", 2=1.2M 5.25", 3=720K 3.5",
   4=1.44M 3.5", 5/6=2.88M 3.5". Регистрация мгновенная и НЕ трогает FDC
   (сброс контроллера + спин мотора стоят секунды — платить их на каждой
   загрузке с CF/USB незачем).

2. При ПЕРВОМ read/write дискеты — `floppy_ensure_media()`: сброс
   контроллера (один раз на шину), `RECALIBRATE`, чтение сектора 0
   (LBA0 всегда C0/H0/S1) и уточнение геометрии по BPB: heads,
   sectors_per_track, total_sectors. CMOS описывает ПРИВОД, а не носитель —
   BPB говорит, что реально вставлено. Data rate пересчитывается по
   секторам на дорожку.

3. Если HD/ED-привод не прочитал сектор 0 на своём rate — повторная
   попытка на 250 kbps (случай DD-дискеты в HD-приводе).

4. Мёртвые объекты захлопываются: если FDC не ответил на сброс или
   recalibrate провалился (привода нет, несмотря на CMOS) — последующие
   запросы падают быстро, без повторных секундных таймаутов.

DMA-буфер — тот же фиксированный физический адрес 0x70000, что и в
legacy-пути fat12_driver: оба транспорта под общим
`kernel_schedule_lock` и одновременно не выполняются.

Обязательные ядро-поля block API (внедряются в use_drivers.c после
загрузки модуля): `floppy_irq_fired_ptr` (флаг IRQ6 из isr.c) и
`schedule_lock_ptr`. Поэтому детект дискет ленивый —
`floppy_ensure_init()` вызывается из внешних API-методов
(`get_info`/`enum_devices`/`resolve_boot_drive`/...), а не из
driver_main(): к моменту первой работы с API указатели уже пришиты.

## Чтение и запись (ATA PIO)

Режим: PIO, строго по 1 сектору за итерацию, LBA28.

```
 ata_pio_read(base, slave, lba, count, buf)      ata_pio_write(...)
        |                                               |
 outb(0x1F6, 0xE0|drive|((lba>>24)&0x0F))  -- выбор диска  старшие 4 бита LBA
 4x inb(0x1F7)                             -- пауза >=400 нс для старых чипов
 outb(0x1F2, 1)                            -- считать 1 сектор
 outb(0x1F3..0x1F5)                        -- LBA 0..23
 outb(0x1F7, 0x20)  READ SECTORS           -- 0x30 WRITE SECTORS для записи
        |
 опрос статуса 0x1F7: ждать BSY=0 && DRQ=1; ERR (бит 0) -> FS_IO_ERROR
        |
 insw(0x1F0, buf512*i, 256)               -- outsw(0x1F0, ...) для записи
        |                                     после записи - ожидание BSY=0
 повторить count раз
```

Перед каждой строковой операцией портов выполняется `cld` (сброс DF) —
гарантия направления `insw/outsw` независимо от состояния флагов вызывающего кода.

Обёртки `ata_read_wrap()`/`ata_write_wrap()` (сигнатура с `void *priv`)
привязывают устройство к его приватным данным `ata_priv_t {base, slave}`
и отсекают LBA > 4 ГБ (граница LBA28).

## Реестр устройств и внешний API

Запись реестра:

```
typedef struct {
    char     name[16];        // "sda", "usb0", ...
    uint32_t sector_count;    // ёмкость в секторах 512
    uint32_t flags;           // BLK_REMOVABLE / BLK_READONLY / BLK_PARTITION
    bool     used;
    int (*read_fn) (void*, uint64_t lba, uint32_t n, void*buf);        // внешние
    int (*write_fn)(void*, uint64_t lba, uint32_t n, const void*buf);  // функции
    void    *priv;            // контекст драйвера-владельца
} block_dev_entry_t;
```

Максимум `MAX_BLOCK_DEVICES = 16` устройств, размер сектора фиксирован —
`SECTOR_SIZE = 512`.

API-структура `block_driver_api_t` (поле `struct_ptr` в `description_driver_api_t`,
тип `DESCR_BLOCKDEVICE_DRIVER`):

| Функция | Назначение |
|---|---|
| `read(dev_id, lba, count, buf)` | чтение секторов; проверка id и `used` |
| `write(dev_id, lba, count, buf)` | запись; `BLK_READONLY` → `FS_ACCESS_DENIED` |
| `get_info(dev_id, block_info_t*)` | имя, размер, секторы, флаги, parent_id/partition_offset |
| `enum_devices(index, block_info_t*)` | перечисление по индексу 0..N-1 |
| `find_by_name("sda", &id)` | поиск по имени (для mount-by-name из userspace) |
| `get_partition / scan_partitions` | скан MBR/EBR: первичные sda1..sda4 и логические sda5.. в extended (см. ниже) |
| `resolve_boot_drive(bios_drive, &id)` | BIOS-диск → id реестра: 0x00/0x01 — fd0/fd1 (приоритет FDC), затем fdu0 (USB-дискета); 0x80+N — N-е устройство НЕ-дискета и НЕ-раздел |
| `register_device(name, sectors, flags, read_fn, write_fn, priv)` | регистрация внешнего устройства, возвращает новый id |
| `malloc_ptr / free_ptr / yield_ptr` | внедряются ядром после загрузки |

Особенность `resolve_boot_drive()`:

- Дискеты: BIOS 0x00/0x01 — поиск привода по имени: сначала fd0/fd1
  (физический FDC), затем fdu0..7 (USB-дискета). Если дискет нет —
  `FS_NOT_FOUND`, VFS перебирает устройства сама.

- Диски/флешки: BIOS 0x80+N — N-е устройство, НЕ являющееся дискетой
  и НЕ являющееся разделом (`BLK_PARTITION` пропускаются — иначе
  sda1/sda5 перехватывали бы boot 0x81 у sdb). Без этой поправки
  регистрация fd0 сдвигала бы ATA/USB-индексы и загрузка с флешки на
  машине с дискетой указывала бы на fd0. Если BIOS-порядок разошёлся с
  реестром — возвращается первое подходящее устройство; VFS всё равно
  валидирует ФС при mount (BPB/superblock), так что ошибка подсказки не
  фатальна.

## Интеграция с ядром

- Загружается **вторым** (`boot_info->modules[1]`) в `drivers_init()`.
- После загрузки ядро внедряет `malloc_ptr`/`free_ptr`/`yield_ptr`,
  `floppy_irq_fired_ptr` (флаг IRQ6) и `schedule_lock_ptr`, проверяет
  `enabled` (true, если найден хотя бы один диск/дискета) и первым
  вызовом `get_info(0)` провоцирует ленивый детект дискет.
- Указатель на API передаётся дальше: FS-драйверам (`fs_apis[i].api->block`)
  и USB-драйверу (`usb_driver_api->block`) — так они получают доступ к диску.
- ФС-драйвер вызывает `block->read(drive_id, lba, count, buf)`, где `drive_id` —
  id в реестре block-драйвера.

## Сборка

```
gcc  -m32 -march=i386 -ffreestanding -fno-common -fno-stack-protector
     -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-pie
     -c drivers/block_driver/block_driver.c -o bin/block_driver.o
gcc  ... -c drivers/block_driver/block_fdc.c    -o bin/block_fdc.o
gcc  ... -c drivers/block_driver/block_floppy.c -o bin/block_floppy.o
nasm -f elf32 drivers/block_driver/block_start.asm -o bin/block_start.o
ld -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
   bin/block_start.o bin/block_driver.o bin/block_fdc.o bin/block_floppy.o \
   bin/drv_ports_io.o bin/dlib.o \
   -o bin/block_driver.elf
```

ELF укладывается в образ сразу после ядра и подхватывается загрузчиком как
модуль 1; его адрес и размер попадают в `boot_info->modules[1]`.

# SefetOS
