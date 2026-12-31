/* Kernel randomness for trusted producers and kernel consumers. */
#ifndef PTOS_KRANDOM_H
#define PTOS_KRANDOM_H

#include "portab.h"

#define KRANDOM_MAX_SAMPLE 64U
#define KRANDOM_MAX_READ 128U

/*
 * Process-context API for valid kernel storage. Only a trusted provider may
 * credit entropy, limited to the conservative estimate for this sample and
 * at most eight bits per byte. Mixing with zero credit is always permitted.
 */
LONG krandom_mix(const void *sample, ULONG length, unsigned credited_bits);
BOOL krandom_ready(void);

/* Zero while unseeded. Changes after invalidation and a fresh initial seed. */
ULONG krandom_epoch(void);

/* Returns EAGAIN without writing before readiness or EINVAL for bad arguments. */
LONG krandom_read(void *output, ULONG length);

/* Draws an unbiased integer in [0, upper), with a bounded retry budget. */
LONG krandom_uniform(ULONG upper, ULONG *output);

/* Drop the key, pool and credit when their freshness can no longer be trusted. */
void krandom_invalidate(void);

/* Primitive conformance test linked by the qualification profile. */
BOOL krandom_known_answers(void);

#endif
