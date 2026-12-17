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

#ifndef KSHA256_H
#define KSHA256_H

#include <stdint.h>
#include <stddef.h>

//Ядерный SHA-256 (FIPS 180-4), freestanding C без зависимостей.
//Схема: hash = SHA256(salt_bytes || password_bytes), соль — hex-строка
//в users.cfg, сравнение хэша — без учёта регистра.

#define KSHA256_DIGEST_SIZE  32   //байт
#define KSHA256_HEX_SIZE     65   //32 байта hex + терминальный ноль

//Одношаговое хэширование произвольного буфера
void ksha256(const uint8_t *data, uint32_t len, uint8_t out_digest[KSHA256_DIGEST_SIZE]);

//Хэш в hex-строку (нижний регистр), out_size >= KSHA256_HEX_SIZE
void ksha256_hex(const uint8_t *digest, char *out_hex);

//Хэширование пароля с солью:
//hash = SHA256(salt_bytes || password_bytes).
//salt_hex — hex-строка соли из users.cfg (чётная длина), password —
//NUL-terminated пароль, out_hex — буфер >= KSHA256_HEX_SIZE.
//Возврат: 0 = ок; -1 = соль пустая/нечётная или password == NULL.
int ksha256_password_hex(const char *salt_hex, const char *password, char *out_hex);

//Сравнение двух hex-хэшей (64 символа) без учёта регистра: хэш в users.cfg
//может быть записан в любом регистре. Возврат: 1 = равны, 0 = нет.
int ksha256_hex_equal_ci(const char *a, const char *b);

//Полная проверка пароля: Вычисляет SHA256(salt || password) и сравнивает
//(без учёта регистра) со stored_hex — записью "hash" из users.cfg.
//Общий код login (Ring 3) и SYS_CHUSER (Ring 0). Возврат: 1 = верен, 0 = нет.
int ksha256_password_verify(const char *salt_hex, const char *password,
                            const char *stored_hex);

#endif /* KSHA256_H */
