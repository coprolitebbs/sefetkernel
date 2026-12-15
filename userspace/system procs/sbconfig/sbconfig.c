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

//sbconfig — настройка драйвера Sound Blaster 16 из Ring 3.
//
//Показывает карточку драйвера (приватный SB16_OP_GET_INFO), читает и пишет
// /config/drivers/sb16.cfg через VFS, и просит драйвер применить параметры на лету
//(SB16_OP_APPLY_CONFIG = перечитать конфиг + пере-детект DSP).
//Штатное применение ioctl-модели:
//Утилита знает о драйвере только op-коды из sb16_user.h, ядро — ничего о SB16.
//
//  sbconfig                — карточка драйвера + конфиг
//  sbconfig apply          — перечитать конфиг, пере-детект DSP
//  sbconfig probe          — apply с включенным probe=1 (scan ISA-ряда)
//  sbconfig set io=0x220 irq=5 dma=1 hdma=5 probe=0
//                          — записать конфиг + применить немедленно
//
//Типовое применение: Посмотреть в BIOS Setup адреса SB16, потом
//"sbconfig set io=..." "sbconfig probe" — и звук, в теории, заведется.

#include "../../include/ustd.h"
#include "../../include/fileattrs.h"
#include "../../include/udrv.h"
#include "../../include/sb16_user.h"

#define CFG_PATH "/config/drivers/sb16.cfg"
#define COL_OK    0x0000FF00
#define COL_WARN  0x00FFFF00
#define COL_ERR   0x00FF4040
#define COL_TXT   0x00FFFFFF
#define ROW0      96
#define ROW_STEP  28

static int srow = ROW0;

//---- Мини-строки (в ustd их нет, тянуть lib не хочется) ----
static int s_eq(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static int s_prefix(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++)
    {
        if (a[i] != b[i]) return 0;
        if (a[i] == '\0') return 1;
    }
    return 1;
}

// ---- Мини-парсер значений (0x.. -> hex, иначе dec) ----
static uint32_t parse_num(const char *s, int *ok)
{
    *ok = 0;
    if (!s || !*s) return 0;
    uint32_t v = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
        s += 2;
        if (!*s) return 0;
        for (; *s; s++)
        {
            char c = *s;
            uint32_t d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return 0;
            v = (v << 4) | d;
        }
    }
    else
    {
        for (; *s; s++)
        {
            if (*s < '0' || *s > '9') return 0;
            v = v * 10 + (uint32_t)(*s - '0');
        }
    }
    *ok = 1;
    return v;
}

// ---- Карточка драйвера ----
static int show_card(void)
{
    int h = drv_open("sb16");
    if (h < 0)
    {
        printf("sbconfig: drv_open(\"sb16\") вернул ошибку (%d)\n", h);
        printf("Драйвер не загружен: слот sb16.drv в boot.cfg?\n");
        return 1;
    }

    sb16_info_t info;
    if (drv_ioctl(h, SB16_OP_GET_INFO, &info, sizeof(info)) != 0)
    {
        printf("sbconfig: SB16_OP_GET_INFO вернул ошибку\n");
        drv_close(h);
        return 1;
    }

    if (info.enabled)
    {
        printf("SB16 DSP %d.%d @%xh  irq=%d dma=%d hdma=%d\n",
            (int)info.dsp_major, (int)info.dsp_minor, info.io,
            info.irq, info.dma, info.hdma);
        if (info.hdma_broken)
            printf("16-bit DMA не работает: S16 отклоняется, только S8/U8\n");
    }
    else
        printf("SB16 не найден (diag=%d val=%x) — см. sb16.cfg/BIOS\n",
            (int)info.diag, info.diag_val);

    printf("rate=%d ch=%d state=%s hw_pos=%d\n",
        info.rate, info.channels,
        info.state == SND_UST_RUNNING ? "ЗАПУЩЕНО" : "ОСТАНОВЛЕНО",
        info.hw_pos);

    //снимок активного потока (универсальный SND_UOP_*), если shared есть
    snd_uctl_t ctl;
    if (drv_ioctl(h, SND_UOP_GET_INFO, &ctl, sizeof(ctl)) == 0)
        printf("ring=%d байт (buf %d x %d) sw=%d underruns=%d\n",
            ctl.ring_bytes, ctl.buf_bytes, ctl.nbufs,
            ctl.sw_pos, ctl.underruns);

    drv_close(h);
    return 0;
}

// ---- Дамп текущего конфига ----
static void show_config(void)
{
    int fd = open(CFG_PATH, FS_OPEN_READ);
    if (fd < 0)
    {
        printf("%s: отсутствует (драйвер на BIOS-дефолтах)\n", CFG_PATH);
        return;
    }
    char buf[513];
    int n = u_read(fd, buf, 512);
    close(fd);
    if (n < 0) n = 0;
    buf[n] = '\0';
    printf("--- %s ---", CFG_PATH);
    //построчно, чтобы не зависеть от ширины экрана
    int i = 0;
    while (i < n && srow < 640 - ROW_STEP)
    {
        char line[72];
        int k = 0;
        while (k < 70 && i < n && buf[i] != '\n') line[k++] = buf[i++];
        while (i < n && buf[i] == '\r') i++;
        if (i < n && buf[i] == '\n') i++;
        line[k] = '\0';
        printf("%s\n", line);
    }
}

// ---- Запись конфига (без libc: ручное форматирование) ----
static char *put_str(char *d, const char *s)
{
    while (*s) *d++ = *s++;
    return d;
}

static char *put_dec(char *d, uint32_t v)
{
    char tmp[12];
    int i = 0;
    do { tmp[i++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    while (i) *d++ = tmp[--i];
    return d;
}

static char *put_hex(char *d, uint32_t v)
{
    char tmp[9];
    int i = 0;
    if (!v) { *d++ = '0'; return d; }
    while (v) { tmp[i++] = "0123456789abcdef"[v & 0xF]; v >>= 4; }
    while (i) *d++ = tmp[--i];
    return d;
}

static int write_config(uint32_t io, uint32_t irq, uint32_t dma,
                        uint32_t hdma, uint32_t probe)
{
    char buf[512];
    char *p = buf;
    p = put_str(p, "//sb16.cfg — записано sbconfig\n{main}\n");
    p = put_str(p, "io=0x");
    p = put_hex(p, io);
    p = put_str(p, "\nirq=");
    p = put_dec(p, irq);
    p = put_str(p, "\ndma=");
    p = put_dec(p, dma);
    p = put_str(p, "\nhdma=");
    p = put_dec(p, hdma);
    p = put_str(p, "\nprobe=");
    p = put_dec(p, probe);
    p = put_str(p, "\n");
    int n = (int)(p - buf);

    int fd = open(CFG_PATH, FS_OPEN_WRITE | FS_OPEN_TRUNCATE | FS_OPEN_CREATE);
    if (fd < 0)
    {
        printf("sbconfig: Не открывается для записи %s (%d)\n", CFG_PATH, fd);
        return 1;
    }
    int w = u_write(fd, buf, n);
    close(fd);
    if (w != n)
    {
        printf("sbconfig: Запись не удалась (%d/%d)\n", w, n);
        return 1;
    }
    printf("%s записан: io=0x%x irq=%d dma=%d hdma=%d probe=%d\n",
        CFG_PATH, io, irq, dma, hdma, probe);
    return 0;
}

// ---- Попросить драйвер перечитать конфиг и передетектить ----
static int apply_config(void)
{
    int h = drv_open("sb16");
    if (h < 0)
    {
        printf("sbconfig: drv_open(\"sb16\") вернул ошибку (%d)", h);
        return 1;
    }
    int rc = drv_ioctl(h, SB16_OP_APPLY_CONFIG, 0, 0);
    if (rc != 0)
    {
        printf("sbconfig: APPLY_CONFIG вернул ошибку (%d) — поток играет?\n", rc);
        drv_close(h);
        return 1;
    }
    drv_close(h);
    printf("sbconfig: Конфиг применен\n");
    return 0;
}

int main(int argc, char *argv[])
{
    printf("sbconfig: Конфигурационная утилита Sound Blaster 16\n");

    if (argc >= 2)
    {
        //apply / probe
        if (s_eq(argv[1], "apply"))
        {
            apply_config();
            show_card();
            return 0;
        }
        if (s_eq(argv[1], "probe"))
        {
            //probe=1 в конфиге, потом apply: драйвер просканирует ISA-ряд
            if (write_config(0x220, 5, 1, 5, 1) == 0)
            {
                apply_config();
                show_card();
            }
            return 0;
        }
        //set k=v ...
        if (s_eq(argv[1], "set"))
        {
            uint32_t io = 0x220, irq = 5, dma = 1, hdma = 5, probe = 0;
            for (int i = 2; i < argc; i++)
            {
                const char *a = argv[i];
                int ok = 0;
                if (s_prefix(a, "io=", 3))           io    = parse_num(a + 3, &ok);
                else if (s_prefix(a, "irq=", 4))  irq   = parse_num(a + 4, &ok);
                else if (s_prefix(a, "dma=", 4))  dma   = parse_num(a + 4, &ok);
                else if (s_prefix(a, "hdma=", 5)) hdma  = parse_num(a + 5, &ok);
                else if (s_prefix(a, "probe=", 6)) probe = parse_num(a + 6, &ok);
                else { printf("sbconfig: неизвестный аргумент '%s'\n", a); return 1; }
                if (!ok)
                {
                    printf("sbconfig: Неправильное значение в '%s'\n", a);
                    return 1;
                }
            }
            if (write_config(io, irq, dma, hdma, probe) == 0)
            {
                apply_config();
                show_card();
            }
            return 0;
        }
        printf("sbconfig: Неизвестная команда '%s'\n", argv[1]);
        printf("Использование: sbconfig [apply|probe|set io=0x220 irq=5 dma=1 hdma=5]\n");
        return 1;
    }

    show_card();
    show_config();
    return 0;
}
