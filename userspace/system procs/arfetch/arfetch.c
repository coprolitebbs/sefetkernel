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

#include "../../include/ustd.h"
#include "../../include/umemory.h"
#include "../../include/udevices.h"
#include "../../include/syscall.h"
#include "../../include/uimage.h"
#include "../../../include-kernel/lib.h"
#include <stdint.h>

// ============ CPUID ============

static void cpuid(uint32_t leaf, uint32_t subleaf,
                  uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ __volatile__(
        "cpuid"
        : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
        : "a"(leaf), "c"(subleaf)
    );
}

static void detect_cpu(char *vendor, char *brand) {
    uint32_t a, b, c, d;

    cpuid(0, 0, &a, &b, &c, &d);
    vendor[0]  = (char)((b)       & 0xFF);
    vendor[1]  = (char)((b >> 8)  & 0xFF);
    vendor[2]  = (char)((b >> 16) & 0xFF);
    vendor[3]  = (char)((b >> 24) & 0xFF);
    vendor[4]  = (char)((d)       & 0xFF);
    vendor[5]  = (char)((d >> 8)  & 0xFF);
    vendor[6]  = (char)((d >> 16) & 0xFF);
    vendor[7]  = (char)((d >> 24) & 0xFF);
    vendor[8]  = (char)((c)       & 0xFF);
    vendor[9]  = (char)((c >> 8)  & 0xFF);
    vendor[10] = (char)((c >> 16) & 0xFF);
    vendor[11] = (char)((c >> 24) & 0xFF);
    vendor[12] = '\0';

    int max_leaf = (int)a;
    brand[0] = '\0';
    if (max_leaf < 0) return;

    cpuid(0x80000000, 0, &a, &b, &c, &d);
    if (a < 0x80000004) return;

    uint32_t *p = (uint32_t *)brand;
    cpuid(0x80000002, 0, &p[0], &p[1], &p[2], &p[3]);
    cpuid(0x80000003, 0, &p[4], &p[5], &p[6], &p[7]);
    cpuid(0x80000004, 0, &p[8], &p[9], &p[10], &p[11]);
    brand[48] = '\0';

    int start = 0;
    while (brand[start] == ' ') start++;
    if (start > 0) {
        int i = 0;
        while (brand[start + i]) { brand[i] = brand[start + i]; i++; }
        brand[i] = '\0';
    }
}

// ============ Числа ============

static void u32_to_dec(uint32_t v, char *out) {
    if (v == 0) { out[0] = '0'; out[1] = '\0'; return; }
    char tmp[12]; int n = 0;
    while (v > 0) { tmp[n++] = '0' + (v % 10); v /= 10; }
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

//Собирает "NN%" — знак '%' кладём прямо в буфер, не через формат,
//иначе ustd.c-овский printf съест его как спецификатор.
//printf у нас пока кривой
static void build_pct_string(uint32_t pct, char *out) {
    u32_to_dec(pct, out);
    int i = 0;
    while (out[i]) i++;
    out[i++] = '%';
    out[i] = '\0';
}

// ============ Art ============
//
// Эмблемы рисуются построчно, каждая строка своим цветом VGA-палитры консоли.
// Позиционирование — \x1B[r;cH.
// Два варианта:
//   arfetch        — хопеш
//   arfetch cat    — кошка Бастет
//

#define LOGO_ROW 2   // верхняя строка логотипа (ANSI-нумерация с 1)
#define LOGO_COL 1   // левая колонка логотипа
#define INFO_COL 34  // колонка блока информации

static const char *const KHOPESH_LINES[] = {
    "\x1B[0m"
            "                            "
            "\x1B[37m▄▄▄▄",
    "\x1B[0m"
            "                             "
            "\x1B[37m███",
    "\x1B[0m"
            "                              "
            "\x1B[37m██",
    "\x1B[0m"
            "                              "
            "\x1B[37m██",
    "\x1B[0m"
            "                              "
            "\x1B[37m█▀",
    "\x1B[0m"
            "                             "
            "\x1B[37m▄██",
    "\x1B[0m"
            "                             "
            "\x1B[37m▐█▐",
    "\x1B[0m"
            "                             "
            "\x1B[37m█▀█",
    "\x1B[0m"
            "                            "
            "\x1B[37m▄█▀▌",
    "\x1B[0m"
            "              "
            "\x1B[37m▄▄"
            "           "
            "\x1B[37m▄█▄█",
    "\x1B[0m"
            "             "
            "\x1B[37m▄▀▐▌"
            "        "
            "\x1B[37m▄▄█▀▄▀",
    "\x1B[0m"
            "            "
            "\x1B[37m▄▀▄███▄█▄▄▄▄███▀█▀",
    "\x1B[0m"
            "           "
            "\x1B[37m▄▀▄██▀█▐█████▀▀▄▀▀",
    "\x1B[0m"
            "        "
            "\x1B[33m▄"
            " "
            "\x1B[37m▄▀▄█▀▀▀▀▀██▄▄▄█▀▀",
    "\x1B[0m"
            "        "
            "\x1B[33m▀▄"
            "\x1B[37m\x1B[43m▀"
            "\x1B[37m██▀",
    "\x1B[0m"
            "        "
            "\x1B[37m▀"
            "\x1B[33m▀▄"
            "\x1B[37m▀▀",
    "\x1B[0m"
            "       "
            "\x1B[37m▒▒"
            " "
            "\x1B[33m▀▄",
    "\x1B[0m"
            "      "
            "\x1B[37m▒▒▒"
            "  "
            "\x1B[33m▀",
    "\x1B[0m"
            "     "
            "\x1B[37m▒▒▒",
    "\x1B[0m"
            "   "
            "\x1B[37m▒▒▒▒",
    "\x1B[0m"
            "  "
            "\x1B[33m▄"
            "\x1B[37m▒▒▒",
    "\x1B[0m"
            "  "
            "\x1B[33m▀"
            "\x1B[37m▒",
    "\x1B[0m"
            "\x1B[33m▄▀",
};

// ---- Бастет (маскот SefetOS): блоки █▀▄, белый, 18 рядов x 28 колонок ----
// Каждый текстовый ряд = 2 пиксельных ряда (полублоки удваивают разрешение):
// ▀ — белый верх/чёрный низ, ▄ — чёрный верх/белый низ, █ — оба белые.
static const char *const CAT_LINES[] = {
    "       ▄███      ███▄       ",
    "      ▄█████    █████▄      ",
    "     ▄███████  ███████▄     ",
    "    ▄██████████████████▄    ",
    "   ▄████████████████████▄   ",
    "  ████████████████████████  ",
    " █████▀▀▀▀████████▀▀▀▀█████ ",
    " ███▄▄▄▄   ▀████▀   ▄▄▄▄███ ",
    " ▀████████████████████████▀ ",
    "   ▀████████▄  ▄████████▀   ",
    "     ▀▀██████▄▄██████▀▀     ",
    "       ▄▄██████████▄▄       ",
    "   ▄▄▀▀▀▀▀▀██████▀▀▀▀▀▀▄▄   ",
    "  ▀██████████████████████▀  ",
    "    ████████████████████    ",
    "    █████ ██ ██ ██ █████    ",
    "   ▄█████▄██▄██▄██▄█████▄   ",
    " ▄████████████████████████▄ ",
};

static const unsigned char CAT_COLORS[] = {
    37, 37, 37, 37, 37, 37, 37, 37, 37,
    37, 37, 37, 37, 37, 37, 37, 37, 37,
};

// Печать логотипа построчно с построчным цветом.
static void draw_art(const char *const *lines, const unsigned char *colors, int n) {
    for (int i = 0; i < n; i++) {
        printf("\x1B[%d;%dH\x1B[%dm%s",
               LOGO_ROW + i, LOGO_COL, (int)colors[i], lines[i]);
    }
    printf("\x1B[0m");
}

//Печать логотипа построчно.
//Цвета зашиты в сами строки ANSI-кодами
//Каждая строка начинается с \x1B[0m — сбрасывает bg, чтобы ведущие пробелы не красились.
static void draw_artc(const char *const *lines, int n) {
    for (int i = 0; i < n; i++) {
        printf("\x1B[%d;%dH%s", LOGO_ROW + i, LOGO_COL, lines[i]);
    }
    printf("\x1B[0m");
}

// ============ Утилиты строк ============

static int str_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (*a == *b);
}

static char lowc(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

// ============ Домен из /config/network/global.cfg ============

//Домен для заголовка "user@domain".
//Конфиг /config/network/global.cfg добавлен под сетевые настройки.
//Для минимизации и ускорения - своя мини-обработка строк вместо библиотеки uconfig
//нет файла или параметра - оставляем пустую строку (подставит "unknown")

//Срезает пробелы/табы по краям строки
static void trim_spaces(char *s) {
    int i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i > 0) {
        int j = 0;
        while (s[i]) { s[j++] = s[i++]; }
        s[j] = '\0';
    }
    int len = 0;
    while (s[len]) len++;
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
}

static void read_domain_cfg(char *out, int cap) {
    out[0] = '\0';

    int fd = open("/config/network/global.cfg", FS_OPEN_READ);
    if (fd < 0) return;

    char buf[1024];
    int total = u_read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (total <= 0) return;
    buf[total] = '\0';

    int in_global = 0;
    int pos = 0;
    while (buf[pos] != '\0') {
        //Очередная строка
        int start = pos;
        while (buf[pos] != '\0' && buf[pos] != '\n') pos++;
        int end = pos;
        if (buf[pos] == '\n') pos++;

        int len = end - start;
        if (len <= 0 || len >= 127) continue;

        //Копия строки
        char line[128];
        for (int i = 0; i < len; i++) line[i] = buf[start + i];
        line[len] = '\0';
        trim_spaces(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;

        if (line[0] == '{') {
            //Секция: {global}?
            in_global = (line[1] == 'g' && line[2] == 'l' && line[3] == 'o' &&
                         line[4] == 'b' && line[5] == 'a' && line[6] == 'l' &&
                         line[7] == '}');
            continue;
        }

        if (!in_global) continue;

        //key=value
        int eq = -1;
        for (int i = 0; line[i] != '\0'; i++) {
            if (line[i] == '=') { eq = i; break; }
        }
        if (eq <= 0) continue;

        //Ключ "domain"? Ключ обрезается, как в парсере конфигов ядра
        char key[16];
        if (eq >= (int)sizeof(key)) continue;
        for (int i = 0; i < eq; i++) key[i] = line[i];
        key[eq] = '\0';
        trim_spaces(key);
        if (!str_eq(key, "domain")) continue;

        //Значение
        int vlen = 0;
        while (line[eq + 1 + vlen] != '\0' && vlen < cap - 1) vlen++;
        for (int i = 0; i < vlen; i++) out[i] = line[eq + 1 + i];
        out[vlen] = '\0';
        trim_spaces(out);
        return;
    }
}

// Причёсывает название CPU, чтобы строка гарантированно влезла в 80 колонок:
// Выбрасывает короткие скобки "(R)"/"(TM)"/"(C)", слова processor/CPU, схлопывает пробелы.
static void tidy_cpu(const char *src, char *dst, int cap) {
    int i = 0, j = 0;
    while (src[i] != '\0' && j < cap) {
        if (src[i] == '(') {
            int k = i + 1;
            while (src[k] != '\0' && src[k] != ')' && (k - i) < 6) k++;
            if (src[k] == ')') { i = k + 1; continue; }
        }
        if (src[i] == ' ') {
            if (j > 0 && dst[j - 1] != ' ') dst[j++] = ' ';
            i++;
            continue;
        }
        int s = i;
        while (src[i] != '\0' && src[i] != ' ' && src[i] != '(') i++;
        int wlen = i - s;
        if (wlen == 9 || wlen == 3) {
            const char *ref = (wlen == 9) ? "processor" : "cpu";
            int match = 1;
            for (int t = 0; t < wlen; t++) {
                if (lowc(src[s + t]) != ref[t]) { match = 0; break; }
            }
            if (match) continue;
        }
        for (int t = 0; t < wlen && j < cap; t++) dst[j++] = src[s + t];
        if (j < cap && src[i] != '\0') dst[j++] = ' ';
    }
    while (j > 0 && dst[j - 1] == ' ') j--;
    dst[j] = '\0';
    if (j > cap - 4) {
        int cut = cap - 4;
        while (cut > 0 && dst[cut] != ' ') cut--;
        dst[cut]     = '.';
        dst[cut + 1] = '.';
        dst[cut + 2] = '.';
        dst[cut + 3] = '\0';
    }
}

// ============ Палитра ANSI ============

//Палитра ANSI — 8 блоков через background-цвета.
//Блок 40 (чёрный) на чёрном фоне не виден — это ожидаемо, зато остальные 7 отлично показывают,
//что консоль жива.
static void draw_palette(void) {
    for (int i = 0; i < 8; i++) {
        printf("\x1B[%dm  \x1B[0m", 40 + i);
    }
}

// ============ Main ============

int main(int argc, char *argv[]) {

    uint32_t cols = 80, rows = 25;
    u_get_console_geometry(&cols, &rows, NULL, NULL);
    if (cols == 0) cols = 80;
    if (rows == 0) rows = 25;

    // ---- Данные ----
    am_mem_info_t mem;
    get_mem_info(&mem);

    uint32_t pitch, bpp, width, height;
    get_fb_info(&pitch, &bpp, &width, &height);

    uint32_t ticks = get_ticks();
    int usb_count  = u_usb_count();
    int locale_idx = u_locale_get();

    char cpu_vendor[16] = {0};
    char cpu_brand[64]  = {0};
    detect_cpu(cpu_vendor, cpu_brand);
    const char *cpu_name = (cpu_brand[0]) ? cpu_brand : cpu_vendor;
    if (cpu_name[0] == '\0') cpu_name = "неизвестен";

    // Укороченное название CPU — гарантированно влезает в строку
    char cpu_tidy[48];
    tidy_cpu(cpu_name, cpu_tidy, 30);

    // Uptime
    uint32_t secs_total = ticks / 100;
    uint32_t secs  = secs_total % 60;
    uint32_t mins  = (secs_total / 60) % 60;
    uint32_t hours = secs_total / 3600;

    // Память — как в free: used / total MiB + процент загрузки
    uint32_t total_kb  = (mem.total_pages * 4096) / 1024;
    uint32_t used_kb   = (mem.used_pages  * 4096) / 1024;
    uint32_t total_mib = total_kb / 1024;
    uint32_t used_mib  = used_kb  / 1024;
    uint32_t load_pct  = total_kb ? (used_kb * 100) / total_kb : 0;

    // ---- Форматирование ----
    char buf_h[12], buf_m[12], buf_s[12];
    char buf_total[12], buf_used[12];
    char buf_w[12], buf_hres[12];
    char buf_usb[12];
    char buf_pct[8];

    u32_to_dec(hours,      buf_h);
    u32_to_dec(mins,       buf_m);
    u32_to_dec(secs,       buf_s);
    u32_to_dec(total_mib,  buf_total);
    u32_to_dec(used_mib,   buf_used);
    u32_to_dec(width,      buf_w);
    u32_to_dec(height,     buf_hres);
    u32_to_dec((uint32_t)usb_count, buf_usb);
    build_pct_string(load_pct, buf_pct);

    const char *locale_name = "??";
    if (locale_idx == 0)      locale_name = "en";
    else if (locale_idx == 1) locale_name = "ru";

    // Пользователь: SYS_GETUSER - Ядро резолвит имя по uid задачи
    //(секции {user:имя} в /config/boot/users.cfg).
    //Без логина (дискетка, загрузка без login.elf) — "unknown"
    char user_buf[32];
    const char *user_str = "unknown";
    if (u_getuser(user_buf, sizeof(user_buf)) >= 0 && user_buf[0] != '\0') {
        user_str = user_buf;
    }

    // Домен: /config/network/global.cfg ({global} domain=).
    //Нет файла или параметра — тоже "unknown"
    char domain_buf[32];
    read_domain_cfg(domain_buf, (int)sizeof(domain_buf));
    const char *domain_str = (domain_buf[0] != '\0') ? domain_buf : "unknown";

    clear_screen();

    // ---- Компактный режим ----
    if (cols < 78 || rows < 20) {
        printf("\x1B[37m");
        printf("  Сефет OС - Системная Информация\n");
        printf("  ==========================\n");
        printf("\x1B[0m");
        printf("\x1B[37mОС:         \x1B[36mСефет ОС\x1B[0m\n");
        printf("\x1B[37mЯдро:       \x1B[36m0.1.0\x1B[0m\n");
        printf("\x1B[37mАптайм:     \x1B[36m%s ч %s м %s с\x1B[0m\n",
               buf_h, buf_m, buf_s);
        printf("\x1B[37mОболочка:      \x1B[36mСехмет\x1B[0m\n");
        printf("\x1B[37mРазрешение: \x1B[36m%s x %s @ %d бпп\x1B[0m\n",
               buf_w, buf_hres, (int)bpp);
        printf("\x1B[37mОЗУ:        \x1B[36m%s / %s Мб (%s)\x1B[0m\n",
               buf_used, buf_total, buf_pct);
        printf("\x1B[37mЦП:         \x1B[36m%s\x1B[0m\n", cpu_tidy);
        printf("\x1B[37mUSB:        \x1B[36m%s устройств\x1B[0m\n", buf_usb);
        printf("\x1B[37mЛокаль:     \x1B[36m%s\x1B[0m\n", locale_name);
        printf("\x1B[37mЦвета:     ");
        draw_palette();
        printf("\n");
        return 0;
    }

    // ---- Широкий режим ----
    printf("\x1B[37m");
    printf("\x1B[2;%dH%s@%s", INFO_COL, user_str, domain_str);
    printf("\x1B[3;%dH==================", INFO_COL);
    printf("\x1B[0m");

    printf("\x1B[4;%dH\x1B[37mОС:\x1B[36m          Сефет ОС\x1B[0m", INFO_COL);
    printf("\x1B[5;%dH\x1B[37mЯдро:\x1B[36m        0.1.0\x1B[0m", INFO_COL);
    printf("\x1B[6;%dH\x1B[37mАптайм:\x1B[36m      %s ч %s м %s с\x1B[0m", INFO_COL,
           buf_h, buf_m, buf_s);
    printf("\x1B[7;%dH\x1B[37mОболочка:\x1B[36m    Сехмет\x1B[0m", INFO_COL);
    printf("\x1B[8;%dH\x1B[37mРазрешение:\x1B[36m  %s x %s @ %d бпп\x1B[0m", INFO_COL,
           buf_w, buf_hres, (int)bpp);
    printf("\x1B[9;%dH\x1B[37mОЗУ:\x1B[36m         %s / %s Мб (%s)\x1B[0m", INFO_COL,
           buf_used, buf_total, buf_pct);
    printf("\x1B[10;%dH\x1B[37mЦП:\x1B[36m          %s\x1B[0m", INFO_COL, cpu_tidy);
    printf("\x1B[11;%dH\x1B[37mUSB:\x1B[36m         %s устройств\x1B[0m", INFO_COL, buf_usb);
    printf("\x1B[12;%dH\x1B[37mЛокаль:\x1B[36m      %s\x1B[0m", INFO_COL, locale_name);
    printf("\x1B[13;%dH\x1B[37mЦвета:\x1B[0m      ", INFO_COL);
    draw_palette();

    // ---- Эмблема (слева) ----
    //По умолчанию — хопеш
    //"arfetch cat" показывает кошку Бастет.
    //Неизвестный аргумент — тоже хопеш.
    const char *want = (argc > 1) ? argv[1] : "khopesh";
    if (str_eq(want, "cat")) {
        draw_art(CAT_LINES, CAT_COLORS,
                 (int)(sizeof(CAT_LINES) / sizeof(CAT_LINES[0])));
    } else {
        draw_artc(KHOPESH_LINES,
                  (int)(sizeof(KHOPESH_LINES) / sizeof(KHOPESH_LINES[0])));
    }

    // Курсор в последнюю строку
    uint32_t cursor_row = (rows > 1) ? (rows - 1) : 1;
    printf("\x1B[%d;1H", cursor_row);

    return 0;
}
