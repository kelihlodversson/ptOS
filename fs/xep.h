/* Native event providers and their devfs subscriptions. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PTOS_XEP_H
#define PTOS_XEP_H

#include "xfs.h"
#include "aspace_types.h"

#define XEP_VERSION 1
#define XEP_NAME_MAX 31
#define XEP_PROCESS_PRIVATE 1U
#define XEP_SINGLE_READER 2U
#define XEP_OVERFLOW_RESET 4U

typedef struct xep_provider XEP_PROVIDER;
typedef struct xep_client XEP_CLIENT;

typedef struct {
    UWORD version, size;
    const char *name;
    unsigned flags, read_size, record_size, capacity, max_clients, client_size;
    /* Side-effect-free check before quota reservation and before binding. */
    BOOL (*may_open)(void);
    LONG (*bind)(XEP_CLIENT *client);
    void (*unbind)(XEP_CLIENT *client);
    BOOL (*matches)(const XEP_CLIENT *client, const void *record);
    void (*recover)(XEP_CLIENT *client);
    void (*consumed)(XEP_CLIENT *client, const void *record);
    LONG (*ioctl_spec)(UWORD command, XFS_IOCTL_SPEC *spec);
    LONG (*ioctl)(XEP_CLIENT *client, UWORD command, void *data, ULONG bytes);
    void (*before_wait)(void);
    void (*idle)(void);
} XEP_OPS;

/* The ops table and name have static storage. Unregister consumes the
 * registration. Each lookup, enumeration result and duplicated cookie owns
 * a separate reference to that exact instance. */
LONG xep_register(const XEP_OPS *ops, XEP_PROVIDER **out);
void xep_unregister(XEP_PROVIDER *provider);
LONG xep_lookup(const char *name, XEP_PROVIDER **out);
LONG xep_next_provider(unsigned *index, XEP_PROVIDER **out);
LONG xep_hold(XEP_PROVIDER *provider);
void xep_release(XEP_PROVIDER *provider);
const char *xep_name(const XEP_PROVIDER *provider);
ULONG xep_node(const XEP_PROVIDER *provider);
UWORD xep_device_number(const XEP_PROVIDER *provider);
BOOL xep_process_private(const XEP_PROVIDER *provider);

/* The provider holds input IRQ exclusion while inspecting clients or
 * publishing. These calls never allocate, sleep or copy to user memory. */
XEP_CLIENT *xep_first(const XEP_PROVIDER *provider);
XEP_CLIENT *xep_next(const XEP_CLIENT *client);
void *xep_context(const XEP_CLIENT *client);
LONG xep_deliver(XEP_CLIENT *client, const void *record);
LONG xep_publish(XEP_PROVIDER *provider, const void *record);
void xep_reset(XEP_CLIENT *client);
void xep_retire(XEP_CLIENT *client);
BOOL xep_started(const XEP_CLIENT *client);
void xep_start(XEP_CLIENT *client);
BOOL xep_reader_thread(const XEP_CLIENT *client);

extern const DEVDRV xep_device;
LONG xep_read(FILEPTR *file, VADDR address, LONG bytes);
LONG xep_ready(const FILEPTR *file, UWORD events);
LONG xep_ioctl_spec(const FILEPTR *file, UWORD command, XFS_IOCTL_SPEC *spec);
LONG xep_ioctl(FILEPTR *file, UWORD command, void *data, ULONG bytes);

#endif
