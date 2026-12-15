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

//mp_platform.h — платформонезависимый интерфейс modplay.
//
//Ядро (modplay.c) не включает ничего платформенного и зовет только функции mp_*.
//Реализации: sefet/mp_sefet.c (SefetOS, сборка build.sh
//с -DSEFET_OS), posix/mp_posix.c (Linux/BSD/macOS), posix/mp_win.c (Windows/mingw64).
//Точки входа: sefet/main_sefet.c и
//posix/main_posix.c — их main() вызывает mp_main(argc, argv).

#ifndef MP_PLATFORM_H
#define MP_PLATFORM_H

#include <stdint.h>

//--------------------------------------------------------------------------
//  Клавиатура
//
//  mp_read_key() — неблокирующий опрос:
//  возвращает код клавиши или 0, если событий нет.
//  Печатные символы возвращаются как их ASCII-код
//  (' ', 'p', 'l', 'q', '+', '-', '[', ']'...), специальные — кодами ниже.
//  События отпускания клавиш и автоповтор модификаторов фильтруются внутри реализации.
//--------------------------------------------------------------------------

#define MPK_NONE    0
#define MPK_ESC     1
#define MPK_CTRL_C  2
#define MPK_ENTER   3
#define MPK_UP      4
#define MPK_DOWN    5
#define MPK_LEFT    6
#define MPK_RIGHT   7

//Неблокирующий опрос:
//Код клавиши или 0 (MPK_NONE), если событий нет
int mp_read_key(void);

//Сбросить очередь ввода (отпускания/автоповтор перед выходом не должны долетать до шелла).
//На POSIX/Windows — пустая операция.
void mp_kbd_drain(void);

//--------------------------------------------------------------------------
//  Консоль
//--------------------------------------------------------------------------

//Сырой вывод в STDOUT (ANSI-последовательности идут как есть)
void mp_console_write(const char *buf, uint32_t len);

//Размер терминала в ячейках. 0 заменяется на 80x25 внутри реализации.
void mp_get_geometry(uint32_t *cols, uint32_t *rows);

//--------------------------------------------------------------------------
//  Файлы
//--------------------------------------------------------------------------

//Загрузить файл целиком (буфер mp_malloc, освободить mp_free). 0 = ошибка.
uint8_t *mp_load_file(const char *path, uint32_t *size);

//1 каталог / 0 не каталог / -1 ошибка
int mp_is_dir(const char *path);

typedef struct mp_dir mp_dir_t;

//Открыть каталог для чтения списка имен
mp_dir_t *mp_opendir(const char *path);

//Следующее имя (валидно до следующего вызова); 0 = конец списка
const char *mp_readdir(mp_dir_t *d);

void mp_closedir(mp_dir_t *d);

//--------------------------------------------------------------------------
//  Аудио
//
//SefetOS:
//  Общая аудио-библиотека uaudio (AC97/SB16), стерео S16_LE.
//POSIX:
//  OSS /dev/dsp (Linux/BSD) или CoreAudio (macOS), при отказе или -wav — WAV-файл
//  (по умолчанию modplay-out.wav,
//  воспроизведение в реальном времени;
//  -fast отключает выдерживание темпа).
//Windows:
//  waveOut (WinMM), при отказе устройства или -wav — WAV-файл.
//--------------------------------------------------------------------------

typedef struct
{
    uint32_t rate;         //фактическая частота (драйвер мог поджать)
    uint32_t channels;     //1 или 2
} mp_audio_fmt_t;

//Задать путь WAV-файла (host-платформы; на SefetOS не делает ничего)
void mp_audio_set_wav(const char *path);

//Быстрый рендер без выдерживания реального времени (host-платформы)
void mp_audio_set_fast(void);

int  mp_audio_init(void);                                //0 = успех
int  mp_audio_configure(uint32_t rate, mp_audio_fmt_t *out);
void mp_audio_start(void);
int  mp_audio_play(const void *buf, uint32_t bytes);     //блокирующая запись
uint32_t mp_audio_buf_bytes(void);                       //размер буфера, байт
void mp_audio_drain(void);                               //дождаться конца вывода
void mp_audio_finish(void);                              //дренаж и закрытие

//--------------------------------------------------------------------------
//  Память и прочее
//--------------------------------------------------------------------------

void *mp_malloc(uint32_t n);
void  mp_free(void *p);

//Пауза планировщика (SefetOS — yield(), host — короткий сон)
void mp_yield(void);

//Инициализация платформы (RAW-режим клавиатуры на SefetOS, termios raw
//на POSIX, VT-режим консоли на Windows) и обратное восстановление
void mp_platform_init(void);
void mp_platform_shutdown(void);

//Точка входа ядра
int mp_main(int argc, char *argv[]);

#endif
