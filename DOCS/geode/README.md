# Нативный драйвер графики Geode GX1 (drivers/geode_gx1_graphic_driver)

`geodegx.drv` — видеодрайвер для платформ AMD Geode GX1 (MediaGX GX1 +
CS5530) — целевого железа проекта (Panasonic Toughbook CF-18). Форк
`vesa_fb.c` с переделанными под нативные регистры функциями: тот же ABI
графического слоя (`DESCR_GRAPHICS_DRIVER`, `gr_driver_t` + `gr_ops_t`),
та же модель simplefb (примитивы рисования остаются слою), но смена
режима и ускорение идут напрямую через железо GX1, минуя BIOS.

Источники аппаратных дефайнов (адреса регистров, раскладка бит, порядок
записей, тайминги PLL):

- AMD Geode GX1 Processor Data Book, rev 5.0 (главы 4, 5, 6);
- Durango SDK из xf86-video-nsc (`src/gfx/rndr_gu1.c`, `disp_gu1.c`,
  `init_gu1.c`, `vid_5530.c`) — эталонная последовательность
  программирования от производителя, работавшая на серийных машинах.

Код драйверов Linux/Xorg не копировался — использованы только общие
принципы обращения к железу.
ВАЖНО: таблица 5-24 Data Book для регистров
0x8104/0x8108 путает старшую и младшую половины (WIDTH/HEIGHT,
SRC_X/SRC_Y, LENGTH/INIT_ERROR, AXIAL/DIAG); раскладка взята по Durango:
`0x8104: [15:0] WIDTH/VECTOR_LENGTH, [31:16] HEIGHT/INIT_ERROR`,
`0x8108: [15:0] SRC_X/AXIAL_ERROR, [31:16] SRC_Y/DIAG_ERROR` (Durango
пишет dword 0x00010004 = «4x1 BLT» в 0x8104).

## Два пути смены режима

### 1. Нативный (основной на GX1)

Драйвер сам программирует Display Controller GX1 (`GX_BASE+0x8300`),
синтезатор DCLK CS5530 (`GX_BASE+0x10000`) и конфигурирует Graphics
Pipeline. Обращений к BIOS int 10h нет: runtime-вызовы VBE на
MediaGX-машинах проходят через VSA/SoftVGA (SMM) и на части машин
оставляют дисплей в текстовом режиме — чёрный экран с мигающим курсором
после смены разрешения.

Нативный путь включается только при **трёх независимых признаках**
MediaGX (после них резервный путь запрещён совсем):

1. CPU — Cyrix/Geode (CPUID «CyrixInstead»);
2. GCR (порт 0x22/0x23, индекс 0xB8) показывает включённую графику
   (биты 1:0 = база GX_BASE, 00 = отключено);
3. LFB stage2 совпадает с `gx_base+0x800000` (Data Book 5.1.3).

MMIO GX_BASE (`GP +0x8100`, `DC +0x8300`, `MC +0x8400`, блок VID
`+0x10000`, всего 0x11000) мапится uncached через `vmm_map_pages_uncached_ptr`;
контрольный пробой — чтение `GP_BLT_STATUS` (0xFFFFFFFF = мимо).

Порядок нативной смены — по Durango `gfx_set_specified_mode`:
unlock → timing off → fifo off → DCLK → геометрия → H/V тайминги →
OCFG → TCFG → GCFG → полярность sync → relock → конфиг GP. Таблица
режимов — стандартные тайминги VESA DMT с PLL-значениями из Durango
(`vid_5530.c CS5530_PLLtable`):

| Режим | DCLK, кГц | Частота |
|---|---|---|
| 640x480x16 | 25175 / 31500 | 60 / 73 Гц |
| 800x600x16 | 36000 / 40000 / 50000 | 56 / 60 / 72 Гц |
| 1024x768x16 | 65000 / 75000 / 78750 | 60 / 70 / 75 Гц |
| 1280x1024x16 | 108000 | 60 Гц |

Нативно поддержан только 16bpp; геометрия вне таблицы таймингов
возвращает ошибку — железо не трогается, экран остаётся в текущем
графическом режиме, userspace получает код ошибки вместо мёртвого
дисплея.

### 2. Резервный (эмуляторы и машины без MediaGX)

Прежняя цепочка 4F02 → 4F03 → 4F01 через реальнорежимный трамплин
`vbe_rm_blob.asm` — как в vesa_fb (тот же протокол валидации ответов
BIOS). Только для эмуляторов: на подтверждённом MediaGX-железе
(`gx_detected`) возвращается `GR_ERR_UNSUPPORTED`.

## Graphics Pipeline (аппаратное ускорение)

У GP нет регистра stride: шаг строки движка задаётся классом ширины в
`GP_BLT_STATUS` (1024/2048 байта, Data Book табл. 5-2). Поэтому:

- нативные режимы 16bpp 640/800/1024 программруются с pitch 2048 байт —
  только при таком классе работает GP-движок;
- 1280x1024 (строка 2560 байт) программируется с фактическим шагом —
  GP там не ускоряет, рисует программный слой;
- режимы с другим pitch аппаратно не ускоряются (software-слой).

Подключаемые примитивы (после ленивой нативной инициализации — первый
`set_mode` происходит уже после регистрации драйвера в слое, к этому
моменту пришиты рантайм-указатели):

- `fill_rect` — сплошная заливка: цвет из `GP_PAT_COLOR_0` (0x8110),
  ROP 0xF0, PM=00. Известный баг GXm: заливка шире 16 пикселей обязана
  начинаться на 16-пиксельной границе — разбивается на два BLT
  (gu1_solid_fill);
- `draw_line` — Bresenham-вектор через `GP_VECTOR_MODE` (оси/направления
  в битах VM_*, ошибка — в AXIAL/DIAG);
- `copy_area` — чтение source из FB гоняет данные через BLT-буферы
  (BB0/BB1, по 816 байт) во внутренней scratchpad RAM; их базы и теги
  программирует бут-код GX-инструкцией CPU_WRITE, которой у драйвера
  нет — фактическая раскладка (2K/3K) **детектируется пробным BLT**
  (`geode_detect_blt_buffers`, по Durango `gu1_detect_blt_buffer_base`).
  Секции копирования не шире полезных байтов обоих буферов; при
  отключённом scratchpad (`GCR[3:2]=0`) копирование отказывает — слой
  копирует программно. Заливка и вектор BLT-буферы не трогают.

SP-регистры GP пишутся 16-битными словами (`gp_write16`). Перед LFB-
операциями движок ждётся (`GP_ST_BUSY/PIPELINE_BUSY/PENDING`).

## Таблица режимов и регистрация

Таблица режимов берётся из stage2 (`vbe.inc` → bootinfo), фильтруется
так же, как в vesa_fb (8bpp, yres < 400, нулевая геометрия, ложный pitch
— прочь), отдаётся слою через `gr_ops_t` (`get_mode_count/get_mode`).
Текущий режим — из `boot->vbe_current` или по `boot->width/height/bpp`.
`driver_main` исполняется до регистрации драйвера в слое (ранняя
нативная инициализация всегда падала на нулевом указателе — она ленивая,
`geode_native_lazy_init` при первой смене режима).

## Загрузка и сборка

Грузится как обычный ELF-модуль из `/adrv` (`load_additional_drivers`) —
`/adrv/geodegx.drv`. В ext2-образе место есть всегда; для FAT12-дискет
комментарий в boot.cfg: geodegx.drv не влезает на 720K.

```
gcc  -m32 -march=i386 -ffreestanding -fno-common -fno-stack-protector
     -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-pie
     -c drivers/geode_gx1_graphic_driver/geodegx.c -o bin/geodegx.o
nasm -f elf32 drivers/geode_gx1_graphic_driver/geode_start.asm -o bin/geode_start.o
ld -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
   bin/geode_start.o bin/geodegx.o bin/drv_ports_io.o bin/dlib.o \
   -o bin/geodegx.elf
```

`vesa.drv` при этом не грузится: на Geode работает geodegx.drv, QEMU
обслуживает fb-fallback ядра (см. комментарии в `boot.cfg`).

# SefetOS
