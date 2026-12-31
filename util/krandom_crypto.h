/* Private fixed-size primitives for the kernel randomness service. */
#ifndef PTOS_KRANDOM_CRYPTO_H
#define PTOS_KRANDOM_CRYPTO_H

#include "portab.h"

#define BLAKE2S_BLOCK_BYTES 64U
#define BLAKE2S_HASH_BYTES 32U
#define CHACHA20_BLOCK_BYTES 64U
#define CHACHA20_KEY_BYTES 32U
#define CHACHA20_STATE_WORDS 16U

struct blake2s_state {
    uint32_t h[8], count[2];
    uint8_t buffer[BLAKE2S_BLOCK_BYTES];
    unsigned buffered;
};

void krandom_blake2s_init(struct blake2s_state *state, const uint8_t *key);
void krandom_blake2s_update(struct blake2s_state *state, const uint8_t *input, size_t length);
void krandom_blake2s_final(struct blake2s_state *state, uint8_t hash[BLAKE2S_HASH_BYTES]);
void krandom_chacha20_init(uint32_t state[CHACHA20_STATE_WORDS], const uint8_t key[CHACHA20_KEY_BYTES]);
void krandom_chacha20_block(uint32_t state[CHACHA20_STATE_WORDS], uint8_t output[CHACHA20_BLOCK_BYTES]);

static inline uint32_t krandom_load_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static inline void krandom_store_le32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static inline void krandom_erase(void *data, size_t length)
{
    volatile uint8_t *bytes = data;

    while (length--)
        *bytes++ = 0;
}

#endif
