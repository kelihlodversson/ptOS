/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2015 Martin Willi
 * Scalar ChaCha20 adapted from Linux v6.12 lib/crypto/chacha.c.
 */
#include "config.h"
#include "krandom_crypto.h"
#include "string.h"

static inline uint32_t rotate_left(uint32_t word, unsigned bits)
{
    return (word << bits) | (word >> (32U - bits));
}

void krandom_chacha20_init(uint32_t state[CHACHA20_STATE_WORDS], const uint8_t key[CHACHA20_KEY_BYTES])
{
    unsigned i;

    state[0] = UINT32_C(0x61707865);
    state[1] = UINT32_C(0x3320646e);
    state[2] = UINT32_C(0x79622d32);
    state[3] = UINT32_C(0x6b206574);
    for (i = 0; i < CHACHA20_KEY_BYTES / 4; i++)
        state[4 + i] = krandom_load_le32(key + 4 * i);
    memset(state + 12, 0, 4 * sizeof(*state));
}

#define QUARTER_ROUND(a, b, c, d) do {                  \
    x[a] += x[b];                                       \
    x[d] = rotate_left(x[d] ^ x[a], 16);                \
    x[c] += x[d];                                       \
    x[b] = rotate_left(x[b] ^ x[c], 12);                \
    x[a] += x[b];                                       \
    x[d] = rotate_left(x[d] ^ x[a], 8);                 \
    x[c] += x[d];                                       \
    x[b] = rotate_left(x[b] ^ x[c], 7);                 \
} while (0)

void krandom_chacha20_block(uint32_t state[CHACHA20_STATE_WORDS], uint8_t output[CHACHA20_BLOCK_BYTES])
{
    uint32_t x[CHACHA20_STATE_WORDS];
    unsigned i;

    memcpy(x, state, sizeof(x));
    for (i = 0; i < 20; i += 2) {
        QUARTER_ROUND(0, 4,  8, 12);
        QUARTER_ROUND(1, 5,  9, 13);
        QUARTER_ROUND(2, 6, 10, 14);
        QUARTER_ROUND(3, 7, 11, 15);
        QUARTER_ROUND(0, 5, 10, 15);
        QUARTER_ROUND(1, 6, 11, 12);
        QUARTER_ROUND(2, 7,  8, 13);
        QUARTER_ROUND(3, 4,  9, 14);
    }
    for (i = 0; i < CHACHA20_STATE_WORDS; i++)
        krandom_store_le32(output + 4 * i, x[i] + state[i]);
    state[12]++;
    krandom_erase(x, sizeof(x));
}
