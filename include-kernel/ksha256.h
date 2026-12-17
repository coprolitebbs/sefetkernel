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

//Ядерный SHA-256 (FIPS 180-4), копия по алгоритму с userspace/system procs/login/sha256.c.
//Нужен для SYS_CHUSER: Аутентификация смены пользователя выполняется в Ring 0
//(см. systemcall_chuser), чтобы Ring 3 не мог запросить чужие креды без пароля.
//Схема та же, что в login: hash = SHA256(salt_bytes || password_bytes).

#define KSHA256_DIGEST_SIZE  32   //байт
#define KSHA256_HEX_SIZE     65   //32 байта hex + терминальный ноль

//Одношаговое хэширование произвольного буфера
void ksha256(const uint8_t *data, uint32_t len, uint8_t out_digest[KSHA256_DIGEST_SIZE]);

//Хэш в hex-строку (нижний регистр), out_size >= KSHA256_HEX_SIZE
void ksha256_hex(const uint8_t *digest, char *out_hex);

#endif /* KSHA256_H */
