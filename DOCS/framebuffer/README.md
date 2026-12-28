# Драйвер фреймбуфера (drivers/fb_driver)

`fb_dr.drv` — базовый видеодрайвер SefetOS и модуль загрузчика номер 0:
предоставляет ядру (`graphic_layer.c`) программные графические примитивы
поверх линейного фреймбуфера, установленный stage2 видеорежим, шрифт
и хранилище обоев. Является fallback-драйвером графического слоя
(приоритет 0): если ни VESA (`vesa.drv`), ни нативный Geode
(`geodegx.drv`) не зарегистрировались, рисование идёт им — в том режиме,
который выставил загрузчик.

## Функционал

- Поддержка BPP 16 (RGB565), 24 (RGB888), 32 (RGBA8888) с автоматическим
  преобразованием цвета (`rgb565()` для 16bpp);
- шрифт фиксированного размера 8x8, встроенный в массив `font_data`
  (CP866-глифы en/ru); ядро пришивает драйверу указатель на таблицу
  шрифтов и функцию поиска глифа активной локали (`font_lookup`) —
  драйвер рисует codepoints UTF-8 по активной локали;
- хранилище обоев: снапшот экрана в kernel heap (`set_wallpaper`
  приходит из userspace уже в формате фреймбуфера — setbg декодирует
  PNG/TGA в raw LFB); `clear` и `clear_tile` возвращают пиксели обоев,
  пока обои не перекрыты.

## Функции (fb_driver_api_t)

| Функция | Что делает |
|---|---|
| `put_pixel(x, y, color)` | пиксель с проверкой границ и конверсией цвета |
| `fill_rect(x, y, w, h, color)` | заливка прямоугольника (по строкам, memset-совместимо) |
| `clear(color)` | очистка экрана; при установленных обоях возвращает обои целиком |
| `draw_char / draw_string / draw_codepoint` | глиф 8x8 по активной локали |
| `draw_hex(dword, x, y)` | 8 hex-цифр (отладка); есть `draw_hex_word`/`draw_hex_byte` |
| `set_fg / set_bg / get_fg / get_bg` | текущие цвета текста/фона консоли |
| `scroll_up(start_y, end_y, line_height)` | сдвиг региона экрана вверх |
| `scroll_rect(x, y, w, h, dy, fill)` | сдвиг прямоугольника с заливкой хвоста |
| `blit(x, y, w, h, src)` | копирование RAM → FB (пиксели в формате текущего bpp, строки без padding) |
| `set_wallpaper(src, size)` | снапшот обоев в kernel heap (malloc_ptr) |
| `clear_tile(x, y, fallback_color)` | тайл 8x8: пиксели обоев или заливка fallback_color (фон «пустой» ячейки консоли) |
| `has_wallpaper()` | есть ли снапшот |
| `font[8]`, `get_active_locale_ptr`, `font_lookup_ptr` | шрифт и локали (внедряются ядром) |
| `malloc_ptr / free_ptr` | kernel heap (внедряются ядром) |

## Входные данные

При старте драйвер читает поля framebuffer-блока структуры `boot_info`
(описание — `include-kernel/bootinfo.h`): адрес LFB, pitch, width, height,
bpp. Драйвер автоматически определяет bytes_pp и переключает режим записи:
16, 24 или 32 бита.

```
typedef struct boot_info
{
    uint32_t magic;
    uint32_t version;
    uint32_t size;

    // framebuffer
    uint32_t framebuffer;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;

    // memory map
    uint32_t e820_addr;
    uint32_t e820_count;

    // filesystem
    filesystem_info_t *fs;

    // modules
    uint32_t module_count;
    module_info_t *modules;

    // strings
    char *cmdline;
    char *loader_name;
} boot_info_t;
```

## Связь с графическим слоем

Ядерный слой `graphic_layer.c` оборачивает API драйвера функциями `uni_*`
(put_pixel/fill_rect/clear/clear_tile/scroll_up/blit/set_wallpaper/...) и
поверх них реализует общий интерфейс `gr_*` (gr_fill_rect, gr_blit,
gr_clear, упаковка цветов gr_pack_color, работа с обоими драйверами).
Драйверы нового поколения (`vesa_fb`, `geodegx`) регистрируются в слое
через `gr_driver_t`; fb_driver остаётся хостом примитивов и обоев.
В делегированном режиме (зарегистрирован оконный менеджер — см.
[wm/chorus/README.md](../wm/chorus/README.md)) все обращения к fb->
гейтятся: ядро ведёт только сетки ячеек терминалов.

## Загрузка

Драйвер поставляется как позиционно-независимый ELF-образ (заголовок
DRV1, `fb_start.asm`). Ядро загружает его через загрузчик ELF
(`load_driver_elf`, `driver_elf.c`):

- копирует секции .text, .rodata, .data, обнуляет .bss;
- обрабатывает релокации R_386_32 и R_386_PC32;
- находит символ `driver_get_api()` и возвращает
  `description_driver_api_t` (`DESCR_FRAMEBUFFER_DRIVER`).

stage2 грузит fb_dr.drv как модуль 0 (`boot_info->modules[0]`); на диске —
`/fb_dr.drv` (ext2) или `/FB_DR.DRV` (FAT12).

## Сборка

```
CFLAGS = -m32 -march=i386 -ffreestanding -fno-common -fno-stack-protector
         -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-pie
nasm -f elf32 drivers/fb_driver/fb_start.asm -o bin/fb_start.o
ld -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
   bin/fb_start.o bin/fb_driver.o bin/drv_ports_io.o bin/dlib.o \
   -o bin/fb_driver.elf
```

# SefetOS
