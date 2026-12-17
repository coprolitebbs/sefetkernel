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

//Ядерный SHA-256 (FIPS 180-4), только freestanding C.
//Алгоритм совпадает с userspace/system procs/login/sha256.c — там он проверяет
//пароли при входе в систему, здесь — при смене пользователя (SYS_CHUSER).

#include "include-kernel/ksha256.h"

static const uint32_t k256[64] =
{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

typedef struct
{
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  block[64];
    uint32_t block_used;
} ksha256_ctx_t;

static inline uint32_t k_rotr32(uint32_t x, uint32_t n)
{
    return (x >> n) | (x << (32 - n));
}

static void ksha256_init(ksha256_ctx_t *ctx)
{
    ctx->state[0] = 0x6a09e667;
    ctx->state[1] = 0xbb67ae85;
    ctx->state[2] = 0x3c6ef372;
    ctx->state[3] = 0xa54ff53a;
    ctx->state[4] = 0x510e527f;
    ctx->state[5] = 0x9b05688c;
    ctx->state[6] = 0x1f83d9ab;
    ctx->state[7] = 0x5be0cd19;
    ctx->bitlen = 0;
    ctx->block_used = 0;
}

//Обработка одного 64-байтового блока (big-endian)
static void ksha256_transform(ksha256_ctx_t *ctx, const uint8_t *block)
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    uint32_t s0, s1, ch, maj, t1, t2;

    for (int i = 0; i < 16; i++)
    {
        w[i] = ((uint32_t)block[i * 4]     << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] <<  8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++)
    {
        s0 = k_rotr32(w[i - 15], 7) ^ k_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        s1 = k_rotr32(w[i - 2], 17) ^ k_rotr32(w[i - 2], 19)  ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

    for (int i = 0; i < 64; i++)
    {
        s1  = k_rotr32(e, 6) ^ k_rotr32(e, 11) ^ k_rotr32(e, 25);
        ch  = (e & f) ^ ((~e) & g);
        t1  = h + s1 + ch + k256[i] + w[i];
        s0  = k_rotr32(a, 2) ^ k_rotr32(a, 13) ^ k_rotr32(a, 22);
        maj = (a & b) ^ (a & c) ^ (b & c);
        t2  = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void ksha256_update(ksha256_ctx_t *ctx, const uint8_t *data, uint32_t len)
{
    ctx->bitlen += (uint64_t)len * 8;

    while (len > 0)
    {
        uint32_t take = 64 - ctx->block_used;
        if (take > len) take = len;

        for (uint32_t i = 0; i < take; i++)
        {
            ctx->block[ctx->block_used + i] = data[i];
        }
        ctx->block_used += take;
        data += take;
        len  -= take;

        if (ctx->block_used == 64)
        {
            ksha256_transform(ctx, ctx->block);
            ctx->block_used = 0;
        }
    }
}

static void ksha256_final(ksha256_ctx_t *ctx, uint8_t *out)
{
    //Длина сообщения в битах — до паддинга
    uint64_t bits = ctx->bitlen;

    //Паддинг: 0x80, нули, 8 байт длины в битах (big-endian)
    uint8_t pad = 0x80;
    ksha256_update(ctx, &pad, 1);

    uint8_t zero = 0;
    while (ctx->block_used != 56)
    {
        ksha256_update(ctx, &zero, 1);
    }

    uint8_t len_bytes[8];
    for (int i = 0; i < 8; i++)
    {
        len_bytes[i] = (uint8_t)(bits >> (56 - i * 8));
    }
    //Дописываем длину: block_used == 56, 8 байт закрывают блок и дают transform
    ksha256_update(ctx, len_bytes, 8);

    for (int i = 0; i < 8; i++)
    {
        out[i * 4]     = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->state[i] >>  8);
        out[i * 4 + 3] = (uint8_t)(ctx->state[i]);
    }
}

void ksha256(const uint8_t *data, uint32_t len, uint8_t out_digest[KSHA256_DIGEST_SIZE])
{
    ksha256_ctx_t ctx;
    ksha256_init(&ctx);
    ksha256_update(&ctx, data, len);
    ksha256_final(&ctx, out_digest);
}

void ksha256_hex(const uint8_t *digest, char *out_hex)
{
    static const char hexdig[] = "0123456789abcdef";
    for (int i = 0; i < KSHA256_DIGEST_SIZE; i++)
    {
        out_hex[i * 2]     = hexdig[(digest[i] >> 4) & 0xF];
        out_hex[i * 2 + 1] = hexdig[digest[i] & 0xF];
    }
    out_hex[KSHA256_DIGEST_SIZE * 2] = '\0';
}
