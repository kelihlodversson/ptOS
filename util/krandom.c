/* SPDX-License-Identifier: GPL-2.0
 * Pool extraction and fast key erasure adapted from Linux v6.12
 * drivers/char/random.c.
 * Copyright (C) 2017-2024 Jason A. Donenfeld <Jason@zx2c4.com>.
 * Copyright Matt Mackall <mpm@selenic.com>, 2003, 2004, 2005.
 * Copyright Theodore Ts'o, 1994, 1995, 1996, 1997, 1998, 1999.
 */
#include "config.h"
#include "gemerror.h"
#include "kowner.h"
#include "krandom.h"
#include "string.h"
#include "krandom_crypto.h"

#define SEED_BITS 256U
#define UNIFORM_DRAWS 16U

/* ptOS currently runs on one CPU. Local IRQ exclusion also prevents
 * timer preemption while a core state transition is in progress.
 */
static struct {
    struct blake2s_state pool;
    uint8_t key[CHACHA20_KEY_BYTES];
    unsigned credit;
    BOOL pool_initialized;
    BOOL seeded;
} random_state;

/* Kept outside the erased state so consumers can discard stale secrets. */
static ULONG ready_epoch;

static void seed_from_pool(void)
{
    struct blake2s_state prf;
    uint8_t digest[BLAKE2S_HASH_BYTES], next_key[BLAKE2S_HASH_BYTES];
    /* Optional architecture words remain zero. Providers mix into the pool. */
    uint8_t block[BLAKE2S_HASH_BYTES + sizeof(uint32_t)] = { 0 };

    krandom_blake2s_final(&random_state.pool, digest);
    krandom_blake2s_init(&prf, digest);
    krandom_blake2s_update(&prf, block, sizeof(block));
    krandom_blake2s_final(&prf, next_key);
    krandom_blake2s_init(&random_state.pool, next_key);
    krandom_erase(next_key, sizeof(next_key));

    block[BLAKE2S_HASH_BYTES] = 1;
    krandom_blake2s_init(&prf, digest);
    krandom_blake2s_update(&prf, block, sizeof(block));
    krandom_blake2s_final(&prf, random_state.key);
    krandom_erase(digest, sizeof(digest));
    random_state.credit = 0;
    if (!random_state.seeded) {
        ready_epoch++;
        if (!ready_epoch)
            ready_epoch = 1;
    }
    random_state.seeded = TRUE;
}

LONG krandom_mix(const void *sample, ULONG length, unsigned credited_bits)
{
    uintptr_t flags;

    if (!sample || !length || length > KRANDOM_MAX_SAMPLE ||
        credited_bits > 8U * length)
        return EINVAL;
    flags = kowner_irq_save();
    if (!random_state.pool_initialized) {
        krandom_blake2s_init(&random_state.pool, NULL);
        random_state.pool_initialized = TRUE;
    }
    krandom_blake2s_update(&random_state.pool, sample, length);
    random_state.credit += credited_bits;
    if (random_state.credit >= SEED_BITS)
        seed_from_pool();
    kowner_irq_restore(flags);
    return E_OK;
}

ULONG krandom_epoch(void)
{
    uintptr_t flags = kowner_irq_save();
    ULONG epoch = random_state.seeded ? ready_epoch : 0;

    kowner_irq_restore(flags);
    return epoch;
}

BOOL krandom_ready(void)
{
    return krandom_epoch() != 0;
}

LONG krandom_read(void *output, ULONG length)
{
    uint32_t state[CHACHA20_STATE_WORDS];
    uint8_t block[CHACHA20_BLOCK_BYTES];
    uint8_t *bytes = output;
    uintptr_t flags;
    ULONG count;

    if (!length)
        return E_OK;
    if (!output || length > KRANDOM_MAX_READ)
        return EINVAL;

    flags = kowner_irq_save();
    if (!random_state.seeded) {
        kowner_irq_restore(flags);
        return EAGAIN;
    }

    krandom_chacha20_init(state, random_state.key);
    krandom_chacha20_block(state, block);
    memcpy(random_state.key, block, CHACHA20_KEY_BYTES);
    count = length < CHACHA20_KEY_BYTES ? length : CHACHA20_KEY_BYTES;
    memcpy(bytes, block + CHACHA20_KEY_BYTES, count);
    bytes += count;
    length -= count;
    while (length) {
        krandom_chacha20_block(state, block);
        count = length < sizeof(block) ? length : sizeof(block);
        memcpy(bytes, block, count);
        bytes += count;
        length -= count;
    }
    krandom_erase(state, sizeof(state));
    krandom_erase(block, sizeof(block));
    kowner_irq_restore(flags);
    return E_OK;
}

LONG krandom_uniform(ULONG upper, ULONG *output)
{
    uint32_t draws[UNIFORM_DRAWS];
    uint32_t threshold;
    unsigned i;
    LONG result;

    if (!upper || !output)
        return EINVAL;
    result = krandom_read(draws, sizeof(draws));
    if (result != E_OK)
        return result;

    threshold = (UINT32_C(0) - upper) % upper;
    result = EAGAIN;
    for (i = 0; i < UNIFORM_DRAWS; i++) {
        if (draws[i] >= threshold) {
            *output = draws[i] % upper;
            result = E_OK;
            break;
        }
    }
    krandom_erase(draws, sizeof(draws));
    return result;
}

void krandom_invalidate(void)
{
    uintptr_t flags = kowner_irq_save();

    krandom_erase(&random_state, sizeof(random_state));
    kowner_irq_restore(flags);
}
