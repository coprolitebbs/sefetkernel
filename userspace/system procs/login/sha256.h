/*
 * Copyright (C) 2026 SefetOS by Dmitry H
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

#ifndef LOGIN_SHA256_H
#define LOGIN_SHA256_H

#include <stdint.h>
#include <stddef.h>

//Компактный SHA-256 для программы login (проверка паролей из /config/boot/users.cfg).

#define SHA256_DIGEST_SIZE  32   //байт
#define SHA256_HEX_SIZE     65   //32 байта hex + терминальный ноль

typedef struct
{
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  block[64];
    uint32_t block_used;
} sha256_ctx_t;

//Одношаговое хэширование произвольного буфера (сообщения до 4 ГБ)
void sha256(const uint8_t *data, uint32_t len, uint8_t out_digest[SHA256_DIGEST_SIZE]);

//Хэш в hex-строку (нижний регистр), out_size >= SHA256_HEX_SIZE
void sha256_hex(const uint8_t *digest, char *out_hex);

#endif
