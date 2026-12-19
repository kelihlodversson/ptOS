/* Directory attachments in the U: namespace. GPL-2.0-or-later. */
#ifndef XFS_JUNCTION_H
#define XFS_JUNCTION_H

#include "portab.h"

#define XFS_JUNCTION_LIMIT 16

typedef enum {
    XFS_JUNCTION_AUTO, XFS_JUNCTION_DEVFS, XFS_JUNCTION_RAMFS,
    XFS_JUNCTION_VOLUMEFS, XFS_JUNCTION_EXT2, XFS_JUNCTION_FAT
} XFS_JUNCTION_TYPE;

/* A path binds an existing directory. With no path, device identifies a
 * physical volume (including a private partition), optionally by UUID. */
typedef struct {
    const char *path;
    const char *options;  /* Provider options, without ro/rw. */
    WORD device;
    const UBYTE *uuid;
    XFS_JUNCTION_TYPE type;
    BOOL readonly;
} XFS_JUNCTION_SOURCE;

LONG xfs_attach_directory(const char *target, const XFS_JUNCTION_SOURCE *source, ULONG *id);
LONG xfs_detach_directory(ULONG id);

#endif
