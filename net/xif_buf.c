/* Bounded native XIF packet storage. GPL version 2 or later. */
#include "emutos.h"
#include "biosext.h"
#include "gemerror.h"
#include "kowner.h"
#include "ptos_xif.h"
#include "string.h"

/* Keep the driver-visible BUF header followed by its payload on both the
 * 32-bit and 64-bit kernels. Pool admission takes a bounded scan. */
_Static_assert(offsetof(BUF, data) == sizeof(BUF), "XIF BUF payload alignment");
static union {
    BUF header;
    char storage[sizeof(BUF) + PTOS_XIF_BUF_CAPACITY];
} pool[PTOS_XIF_BUF_COUNT];

static BUF *allocate(unsigned long capacity, unsigned long headroom)
{
    BUF *buf = NULL;
    uintptr_t irq;
    unsigned i;

    if (capacity > PTOS_XIF_BUF_CAPACITY || headroom > capacity)
        return NULL;
    irq = kowner_irq_save();
    for (i = 0; i < PTOS_XIF_BUF_COUNT; i++) {
        if (!pool[i].header.links) {
            buf = &pool[i].header;
            *buf = (BUF){
                .buflen = sizeof(*buf) + capacity,
                .dstart = buf->data + headroom,
                .dend = buf->data + headroom,
                .links = 1,
            };
            break;
        }
    }
    kowner_irq_restore(irq);
    return buf;
}

BUF *_cdecl buf_alloc(unsigned long size, unsigned long reserve, short mode)
{
    unsigned long padding = reserve & 1;

    if ((mode != BUF_NORMAL && mode != BUF_ATOMIC) ||
        size > PTOS_XIF_BUF_CAPACITY || reserve > size)
        return NULL;
    return allocate(size + padding, reserve + padding);
}

static BUF *copy_buffer(const BUF *source, unsigned long capacity, unsigned long headroom)
{
    BUF *buf = allocate(capacity, headroom);

    if (buf) {
        size_t used = source->dend - source->dstart;

        memcpy(buf->dstart, source->dstart, used);
        buf->dend += used;
        buf->info = source->info;
        buf->ethernet_stripped = source->ethernet_stripped;
        if (buf->ethernet_stripped)
            memcpy(buf->ethernet_header, source->ethernet_header, sizeof(buf->ethernet_header));
    }
    return buf;
}

BUF *_cdecl buf_clone(BUF *buf, short mode)
{
    if (mode != BUF_NORMAL && mode != BUF_ATOMIC)
        return NULL;
    return copy_buffer(buf, buf->buflen - sizeof(*buf), BUF_LEAD_SPACE(buf));
}

BUF *_cdecl buf_reserve(BUF *buf, long reserve, short end)
{
    unsigned long headroom = BUF_LEAD_SPACE(buf), tailroom = BUF_TRAIL_SPACE(buf);
    BUF *replacement;

    if (reserve < 0 || reserve > PTOS_XIF_BUF_CAPACITY)
        return NULL;
    reserve = (reserve + 1) & ~1L;
    switch (end) {
    case BUF_RESERVE_START:
        if (headroom >= (unsigned long)reserve)
            return buf;
        headroom = reserve;
        break;
    case BUF_RESERVE_END:
        if (tailroom >= (unsigned long)reserve)
            return buf;
        tailroom = reserve;
        break;
    default:
        return NULL;
    }
    replacement = copy_buffer(buf, headroom + (buf->dend - buf->dstart) + tailroom, headroom);
    if (replacement)
        buf_deref(buf, BUF_NORMAL);
    return replacement;
}

void _cdecl buf_ref(BUF *buf)
{
    uintptr_t irq = kowner_irq_save();

    if (buf->links <= 0 || buf->links == INT16_MAX)
        panic("XIF: invalid buffer retain");
    buf->links++;
    kowner_irq_restore(irq);
}

static void release_locked(BUF *buf)
{
    if (buf->links <= 0 || (buf->links == 1 && buf->queue))
        panic("XIF: invalid buffer release");
    buf->links--;
}

void _cdecl buf_deref(BUF *buf, short mode)
{
    uintptr_t irq = kowner_irq_save();

    UNUSED(mode);
    release_locked(buf);
    kowner_irq_restore(irq);
}

void _cdecl buf_free(BUF *buf, short mode)
{
    buf_deref(buf, mode);
}

short _cdecl if_enqueue(struct ifq *queue, BUF *buf, short priority)
{
    uintptr_t irq = kowner_irq_save();
    short result = E_OK;

    if (buf->links <= 0)
        panic("XIF: enqueue of released buffer");
    if (buf->queue) {
        result = EALREADY;
    } else if (queue->qlen >= queue->maxqlen) {
        result = ENSMEM;
    } else {
        if ((unsigned short)priority >= IF_PRIORITIES)
            priority = IF_PRIORITIES - 1;
        buf->queue = queue;
        buf->link3 = NULL;
        if (queue->qlast[priority])
            queue->qlast[priority]->link3 = buf;
        else
            queue->qfirst[priority] = buf;
        queue->qlast[priority] = buf;
        queue->qlen++;
    }
    if (result != E_OK)
        release_locked(buf);
    kowner_irq_restore(irq);
    return result;
}

static BUF *dequeue_locked(struct ifq *queue)
{
    unsigned priority;
    BUF *buf;

    if (!queue->qlen)
        return NULL;
    priority = queue->curr >> 1;
    if (!queue->qfirst[priority]) {
        priority ^= 1;
        queue->curr = priority << 1;
    }
    buf = queue->qfirst[priority];
    queue->qfirst[priority] = buf->link3;
    if (!buf->link3)
        queue->qlast[priority] = NULL;
    buf->link3 = NULL;
    buf->queue = NULL;
    /* FreeMiNT's two-class round robin gives class one two turns. */
    queue->curr = (queue->curr + IF_PRIORITIES - priority) & 3;
    queue->qlen--;
    return buf;
}

BUF *_cdecl if_dequeue(struct ifq *queue)
{
    uintptr_t irq = kowner_irq_save();
    BUF *buf = dequeue_locked(queue);

    kowner_irq_restore(irq);
    return buf;
}

void _cdecl if_flushq(struct ifq *queue)
{
    uintptr_t irq = kowner_irq_save();
    BUF *buf;

    while ((buf = dequeue_locked(queue)))
        release_locked(buf);
    queue->curr = 0;
    kowner_irq_restore(irq);
}
