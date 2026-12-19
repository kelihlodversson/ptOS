/* Retained window-zero metadata and screen storage for one AES context. */
#ifndef LIBAES_DESKTOP_STATE_H
#define LIBAES_DESKTOP_STATE_H
#include "libaes.h"
typedef struct {
    OBJECT *tree;
    WORD root;
    BOOL installed;
    struct desktop_region *regions;
    void *screen_buffer;
    LONG screen_bytes;
    struct vdi_surface *surface;
    struct vdi_surface *paint_source, *paint_surface, *paint_retired;
    ULONG paint_owner, paint_revision, started_revision;
    int paint_fd;
    BOOL paint_ready;
    WORD paint_width, paint_height;
    WORD surface_width, surface_height;
} AES_DESKTOP_STATE;
#endif
