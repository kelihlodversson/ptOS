/* SPDX-License-Identifier: GPL-2.0 OR MIT
 * Copyright (C) 2015-2019 Jason A. Donenfeld. All Rights Reserved.
 * Adapted from Linux v6.12 lib/crypto/blake2s*.c and include/crypto/blake2s.h.
 * The kernel randomness pool uses fixed 32-byte hashes and keys.
 */
#include "config.h"
#include "krandom_crypto.h"
#include "string.h"

static const uint32_t blake2s_iv[8] = {
    UINT32_C(0x6a09e667), UINT32_C(0xbb67ae85), UINT32_C(0x3c6ef372), UINT32_C(0xa54ff53a),
    UINT32_C(0x510e527f), UINT32_C(0x9b05688c), UINT32_C(0x1f83d9ab), UINT32_C(0x5be0cd19),
};

static const uint8_t sigma[10][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
    { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
    { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
    { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
    { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};

static inline uint32_t rotate_right(uint32_t word, unsigned bits)
{
    return (word >> bits) | (word << (32U - bits));
}

#define G(r, i, a, b, c, d) do {                        \
    v[a] += v[b] + m[sigma[r][2 * (i)]];                \
    v[d] = rotate_right(v[d] ^ v[a], 16);               \
    v[c] += v[d];                                       \
    v[b] = rotate_right(v[b] ^ v[c], 12);               \
    v[a] += v[b] + m[sigma[r][2 * (i) + 1]];            \
    v[d] = rotate_right(v[d] ^ v[a], 8);                \
    v[c] += v[d];                                       \
    v[b] = rotate_right(v[b] ^ v[c], 7);                \
} while (0)

static void compress(struct blake2s_state *state, const uint8_t block[BLAKE2S_BLOCK_BYTES],
                     unsigned bytes, BOOL final)
{
    uint32_t m[16], v[16];
    unsigned i;

    state->count[0] += bytes;
    state->count[1] += state->count[0] < bytes;
    for (i = 0; i < 16; i++)
        m[i] = krandom_load_le32(block + 4 * i);
    memcpy(v, state->h, sizeof(state->h));
    memcpy(v + 8, blake2s_iv, sizeof(blake2s_iv));
    v[12] ^= state->count[0];
    v[13] ^= state->count[1];
    if (final)
        v[14] ^= UINT32_MAX;
    for (i = 0; i < 10; i++) {
        G(i, 0, 0, 4,  8, 12);
        G(i, 1, 1, 5,  9, 13);
        G(i, 2, 2, 6, 10, 14);
        G(i, 3, 3, 7, 11, 15);
        G(i, 4, 0, 5, 10, 15);
        G(i, 5, 1, 6, 11, 12);
        G(i, 6, 2, 7,  8, 13);
        G(i, 7, 3, 4,  9, 14);
    }
    for (i = 0; i < 8; i++)
        state->h[i] ^= v[i] ^ v[i + 8];
    krandom_erase(m, sizeof(m));
    krandom_erase(v, sizeof(v));
}

void krandom_blake2s_init(struct blake2s_state *state, const uint8_t *key)
{
    unsigned keybytes = key ? BLAKE2S_HASH_BYTES : 0;

    memset(state, 0, sizeof(*state));
    memcpy(state->h, blake2s_iv, sizeof(state->h));
    state->h[0] ^= UINT32_C(0x01010000) | (keybytes << 8) | BLAKE2S_HASH_BYTES;
    if (key) {
        memcpy(state->buffer, key, keybytes);
        state->buffered = BLAKE2S_BLOCK_BYTES;
    }
}

void krandom_blake2s_update(struct blake2s_state *state, const uint8_t *input, size_t length)
{
    unsigned available = BLAKE2S_BLOCK_BYTES - state->buffered;

    if (!length)
        return;
    if (length > available) {
        memcpy(state->buffer + state->buffered, input, available);
        compress(state, state->buffer, BLAKE2S_BLOCK_BYTES, FALSE);
        state->buffered = 0;
        input += available;
        length -= available;
    }
    while (length > BLAKE2S_BLOCK_BYTES) {
        compress(state, input, BLAKE2S_BLOCK_BYTES, FALSE);
        input += BLAKE2S_BLOCK_BYTES;
        length -= BLAKE2S_BLOCK_BYTES;
    }
    memcpy(state->buffer + state->buffered, input, length);
    state->buffered += length;
}

void krandom_blake2s_final(struct blake2s_state *state, uint8_t hash[BLAKE2S_HASH_BYTES])
{
    unsigned i;

    memset(state->buffer + state->buffered, 0, BLAKE2S_BLOCK_BYTES - state->buffered);
    compress(state, state->buffer, state->buffered, TRUE);
    for (i = 0; i < 8; i++)
        krandom_store_le32(hash + 4 * i, state->h[i]);
    krandom_erase(state, sizeof(*state));
}
