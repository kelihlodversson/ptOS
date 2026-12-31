/* Trusted virtio entropy provider lifecycle. GPL version 2 or later. */
#ifndef PTOS_VIRTIO_RNG_H
#define PTOS_VIRTIO_RNG_H

void virtio_rng_init(void);
void virtio_rng_poll(void);
void virtio_rng_stop(void);

#endif
