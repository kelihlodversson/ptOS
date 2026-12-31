/* Hosted tests for the kernel randomness service. GPL version 2 or later. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "gemerror.h"
#include "kowner.h"
#include "krandom.h"

/* Fixtures generated with hashlib.blake2s and OpenSSL ChaCha20. */
static const uint8_t first_read[] = {
    0xfb, 0x0a, 0x86, 0x11, 0x3a, 0x7a, 0x91, 0xc6,
    0x47, 0x23, 0x2b, 0x87, 0xcd, 0x33, 0xdd, 0xcb,
    0x1d, 0x4b, 0xc5, 0x2c, 0x2e, 0x41, 0x33, 0x6a,
    0x84, 0xc9, 0xb8, 0x56, 0x9d, 0x68, 0x3f, 0x12,
    0xf1, 0xd0, 0x2d, 0x3b, 0xc4, 0xc2, 0xe8, 0x26,
    0xeb, 0x38, 0x00, 0xb3, 0x09, 0x3e, 0x19, 0xbb,
    0xd4, 0x6e, 0xed, 0x49, 0x1b, 0x04, 0x63, 0x85,
    0xd5, 0x26, 0x7d, 0x9e, 0xca, 0xc3, 0xd2, 0x78,
    0x49, 0x97, 0xa6, 0x32, 0xab, 0x4b, 0x1c, 0x47,
    0x3a, 0x4b, 0x59, 0x56, 0x02, 0xbf, 0xff, 0x8d,
    0xc8, 0x6f, 0x93, 0x57, 0x6e, 0x8f, 0x21, 0xe8,
    0x8d, 0xdd, 0xb5, 0x3a, 0x39, 0x11, 0x04, 0xe3,
    0x23, 0x5f, 0x1f, 0xa0, 0x47, 0x2f, 0x72, 0xa8,
    0x74, 0x8f, 0xe1, 0xd9, 0x10, 0x8a, 0x43, 0x9a,
    0x61, 0x24, 0x2c, 0x34, 0xfa, 0x6d, 0x4a, 0x4e,
    0xd8, 0x39, 0x0d, 0xf5, 0x7d, 0x32, 0x38, 0xa1,
};

static const uint8_t next_read[] = {
    0xf2, 0x24, 0xc7, 0x2f, 0x0c, 0x25, 0x74, 0x24,
    0x33, 0x62, 0x56, 0x47, 0x80, 0x3e, 0x3e, 0x18,
    0xf6, 0x36, 0xc8, 0xb8, 0xe6, 0x29, 0xce, 0xe0,
    0x6c, 0x41, 0x64, 0x3b, 0x59, 0xea, 0x83, 0xdc,
};

static const uint8_t after_reseed[] = {
    0x08, 0x0e, 0x8f, 0x9e, 0x17, 0xfb, 0x0a, 0xb8,
    0x06, 0x5e, 0x7f, 0xea, 0x37, 0x29, 0x54, 0x1c,
    0x22, 0x30, 0x33, 0x9d, 0x0a, 0x94, 0x31, 0x76,
    0xc2, 0x89, 0x6e, 0x87, 0xcc, 0x5c, 0xf5, 0xa4,
};

static BOOL irq_locked;

uintptr_t kowner_irq_save(void)
{
    assert(!irq_locked);
    irq_locked = TRUE;
    return 17;
}

void kowner_irq_restore(uintptr_t flags)
{
    assert(irq_locked && flags == 17);
    irq_locked = FALSE;
}

static void assert_unseeded(void)
{
    uint8_t actual = 0xa5;
    ULONG uniform = 0xa5;

    assert(!krandom_ready());
    assert(krandom_epoch() == 0);
    assert(krandom_read(&actual, sizeof(actual)) == EAGAIN);
    assert(actual == 0xa5);
    assert(krandom_uniform(7, &uniform) == EAGAIN);
    assert(uniform == 0xa5);
}

int main(void)
{
    uint8_t sample[128], actual[KRANDOM_MAX_READ];
    ULONG uniform, epoch;
    unsigned i;

    assert(krandom_known_answers());
    for (i = 0; i < sizeof(sample); i++)
        sample[i] = i;
    assert_unseeded();
    assert(krandom_mix(NULL, 1, 0) == EINVAL);
    assert(krandom_mix(sample, 0, 0) == EINVAL);
    assert(krandom_mix(sample, KRANDOM_MAX_SAMPLE + 1, 0) == EINVAL);
    assert(krandom_mix(sample, 1, 9) == EINVAL);
    assert(krandom_read(NULL, 0) == E_OK);
    assert(krandom_read(NULL, 1) == EINVAL);
    assert(krandom_read(actual, KRANDOM_MAX_READ + 1) == EINVAL);
    assert(krandom_uniform(0, &uniform) == EINVAL);
    assert(krandom_uniform(1, NULL) == EINVAL);
    assert(krandom_mix(sample, 40, 0) == E_OK);
    assert_unseeded();

    assert(krandom_mix(sample + 40, 31, 248) == E_OK);
    assert(krandom_mix(sample + 71, 1, 7) == E_OK);
    assert_unseeded();
    assert(krandom_mix(sample + 72, 1, 1) == E_OK);
    assert(krandom_ready());
    epoch = krandom_epoch();
    assert(epoch != 0);
    assert(krandom_read(actual, sizeof(actual)) == E_OK);
    assert(!memcmp(actual, first_read, sizeof(first_read)));
    assert(krandom_read(actual, sizeof(next_read)) == E_OK);
    assert(!memcmp(actual, next_read, sizeof(next_read)));

    assert(krandom_mix(sample + 96, 32, 256) == E_OK);
    assert(krandom_epoch() == epoch);
    assert(krandom_read(actual, sizeof(after_reseed)) == E_OK);
    assert(!memcmp(actual, after_reseed, sizeof(after_reseed)));

    for (i = 0; i < 16; i++) {
        assert(krandom_uniform(7, &uniform) == E_OK && uniform < 7);
        assert(krandom_uniform(1, &uniform) == E_OK && uniform == 0);
    }
    assert(krandom_mix(sample, 31, 248) == E_OK);
    krandom_invalidate();
    assert(krandom_mix(sample, 1, 8) == E_OK);
    assert_unseeded();
    assert(krandom_mix(sample + 1, 31, 248) == E_OK);
    assert(krandom_ready() && krandom_epoch() != epoch);
    assert(!irq_locked);
    puts("Kernel randomness known answers, readiness and key erasure passed.");
    return 0;
}
