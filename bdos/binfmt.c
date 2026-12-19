/*
 * binfmt.c - boot configuration and bounded executable redirection (#944)
 * Copyright (C) 2026 The pTOS development team.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "emutos.h"
#include "fs.h"
#include "mem.h"
#include "proc.h"
#include "bdosstub.h"
#include "gemerror.h"
#include "kheap.h"
#include "tosvars.h"
#include "binfmt.h"
#include "exec_path.h"
#include "pexecve.h"
#include "string.h"
#include "rootfs.h"
#include "xfs_bio_disk.h"
#if CONF_WITH_EXT2
#include "ext2_xfs.h"
#endif

static BINFMT_REGISTRY registry;
static WORD config_device;
static BOOL config_is_physical;

static void *allocate(ULONG size)
{
#if CONF_WITH_KHEAP
    return kalloc(size);
#else
    return xmxalloc(size, MX_PREFTTRAM);
#endif
}

static void release(void *p)
{
#if CONF_WITH_KHEAP
    kfree(p);
#else
    if (p) xmfree(p);
#endif
}

static void report(ULONG line, const char *message, void *argument)
{
    (void)argument;
    kcprintf("PTOS.INI:%lu: %s\n", (unsigned long)line, message);
}

void binfmt_boot_init(WORD device, BOOL physical)
{
    struct config_work {
        BINFMT_PARSER parser;
        char line[BINFMT_LINE + 2];
        UBYTE input[256];
    } *work;
    LONG handle, rc, closed;
    ULONG line = 1, used = 0, total = 0, i;
    BOOL overlong = FALSE;

    memset(&registry, 0, sizeof(registry));
    registry.rootdrive = ROOTFS_DRIVE;
    config_device = device;
    config_is_physical = physical;
    if (device < 0 || device >= XFS_BIO_DEVICE_COUNT) {
        kcprintf("PTOS.INI: invalid boot drive\n");
        registry.root.invalid = TRUE;
        return;
    }
    handle = xfs_open_boot_config(device,physical);
    if (handle == EFILNF || handle == EPTHNF) return;
    if (handle < 0) {
        registry.root.invalid = TRUE;
        kcprintf("PTOS.INI: cannot open boot configuration (%ld)\n", (long)handle);
        return;
    }
    work = allocate(sizeof(*work));
    rc = work ? E_OK : ENSMEM;
    if (!work) goto done;
    binfmt_parser_init(&work->parser, &registry, ROOTFS_DRIVE, report, NULL);
    for (;;) {
        rc = kdos_fread(handle, sizeof(work->input), (long)work->input);
        if (rc <= 0) break;
        for (i = 0; i < (ULONG)rc; i++) {
            int c = work->input[i];
            if (++total > 65536UL) { rc = ERANGE; goto done; }
            if (c == '\n') {
                work->line[used] = 0;
                binfmt_config_line(&work->parser, work->line, used, overlong, line++);
                used = 0; overlong = FALSE;
            } else if (used < BINFMT_LINE + 1) work->line[used++] = c;
            else overlong = TRUE;
        }
    }
    if (rc == E_OK) {
        if (used || overlong) {
            work->line[used] = 0;
            binfmt_config_line(&work->parser, work->line, used, overlong, line);
        }
        binfmt_config_end(&work->parser);
    }
done:
    closed = kdos_fclose(handle);
    if (rc >= 0 && closed < 0) rc = closed;
    if (rc < 0) {
        registry.count = registry.mount_count = 0;
        registry.fat = registry.ramfs = (PTOS_FS_DEFAULTS){0};
        registry.root.invalid = TRUE;
        kcprintf("PTOS.INI: configuration discarded (%ld)\n", (long)rc);
    }
    release(work);
}

static LONG root_device(const UBYTE uuid[16])
{
    WORD drive, limit = BLKDEVNUM;
    LONG match = EDRIVE;

#if XFS_BIO_PARTITION_SLOTS
    limit = xfs_bio_device_limit();
#endif
    for (drive = 2; drive < limit; drive++) {
        XFS_BIO_VOLUME volume;
        LONG matches = 0;

        if (xfs_bio_volume(drive,FALSE,&volume) < 0)
            continue;
#if CONF_WITH_GPT_SUPPORT
        matches = !memcmp(uuid,volume.guid,16);
#endif
#if CONF_WITH_EXT2
        if (!matches)
            matches = ext2_probe_uuid(drive,uuid);
        if (matches < 0)
            return matches;
#endif
        if (matches) {
            if (match >= 0)
                return EEXIST;
            match = drive;
        }
    }
    return match;
}

LONG binfmt_bind_system_root(WORD override, BOOL require_ext2)
{
    const PTOS_ROOT_CONFIG *root = &registry.root;
    LONG device = config_device;
    LONG rc;

    if (override >= 0 && !require_ext2)
        return xfs_bind_root_alias(override,FALSE);
    if (root->invalid)
        return EINVAL;
    if (root->specified) {
        device = root_device(root->uuid);
        if (device == EEXIST) {
            kcprintf("PTOS.INI: fsroot UUID is ambiguous\n");
            return device;
        }
        if (device == E_CHNG || (device < 0 && !root->fallback))
            return device;
    } else if (require_ext2) {
        device = default_bootdev;
    } else if (!config_is_physical || (bootdev >= 0 && bootdev < BLKDEVNUM &&
                                      (drvbits & (1UL << bootdev)))) {
        return xfs_bind_root_alias(bootdev,FALSE);
    }
    if (device >= 0) {
#if CONF_WITH_EXT2
        if (require_ext2 && !ext2_partition(device)) {
            kcprintf("pt/login: the system drive must be ext2\n");
            return EMEDIA;
        }
#endif
        rc = xfs_bind_system_root(device,root->specified || require_ext2,
                                  root->specified ? root->uuid : NULL);
        if (rc == E_OK || rc == E_CHNG || !root->specified || !root->fallback)
            return rc;
    }
    kcprintf("PTOS.INI: fsroot unavailable, using the boot volume\n");
#if CONF_WITH_EXT2
    if (require_ext2 && !ext2_partition(config_device)) {
        kcprintf("pt/login: the system drive must be ext2\n");
        return EMEDIA;
    }
#endif
    return config_is_physical ? xfs_bind_system_root(config_device,TRUE,NULL) :
                                xfs_bind_root_alias(config_device,TRUE);
}

static BOOL mount_prefix(const char *prefix, const char *path)
{
    size_t length = strlen(prefix);

    return length && !strncmp(prefix, path, length) &&
           (!path[length] || path[length] == '/');
}

static ULONG mount_dependencies(unsigned index)
{
    const PTOS_MOUNT_CONFIG *mount = &registry.mounts[index];
    unsigned i;
    ULONG dependencies = 0;

    for (i = 0; i < registry.mount_count; i++) {
        const PTOS_MOUNT_CONFIG *other = &registry.mounts[i];

        if ((i != index && strlen(other->target) < strlen(mount->target) &&
             mount_prefix(other->target, mount->target)) ||
            (mount->source[0] == 'U' && mount_prefix(other->target, mount->source)))
            dependencies |= 1UL << i;
    }
    return dependencies;
}

static LONG mount_system_directory(const PTOS_MOUNT_CONFIG *mount, ULONG *id)
{
    XFS_JUNCTION_SOURCE source = { .device = -1, .type = mount->type, .readonly = mount->readonly,
                                   .options = mount->options };
    char boot_path[] = "A:/";
    LONG device;

    if (mount->invalid) return EINVAL;
    source.path = mount->source;
    if (!*source.path)
        source.path = mount->type == XFS_JUNCTION_DEVFS ? "V:/dev" : "V:/ram";
    else if (mount->by_uuid) {
        device = root_device(mount->uuid);
        if (device < 0) return device;
        source.device = device;
        source.uuid = mount->uuid;
        source.path = NULL;
    } else if (!strncasecmp(source.path, "BOOT", sizeof("BOOT"))) {
        if (config_is_physical) {
            source.device = config_device;
            source.path = NULL;
        } else {
            boot_path[0] += config_device;
            source.path = boot_path;
        }
    } else if (!strncasecmp(source.path, "ROOT", sizeof("ROOT"))) {
        source.path = "U:/";
    }
    return xfs_attach_directory(mount->target, &source, id);
}

LONG binfmt_mount_system_directories(void)
{
    ULONG attachments[XFS_JUNCTION_LIMIT], pending = (1UL << registry.mount_count) - 1;
    ULONG failed = 0;
    unsigned i, installed = 0;
    LONG failure = registry.mounts_invalid || (registry.mount_count && registry.root.invalid) ? EINVAL : E_OK;

    while (pending && failure == E_OK) {
        ULONG previous = pending;

        for (i = 0; i < registry.mount_count; i++) {
            const PTOS_MOUNT_CONFIG *mount = &registry.mounts[i];
            ULONG dependencies;
            LONG rc;

            if (!(pending & (1UL << i))) continue;
            dependencies = mount_dependencies(i);
            if (!mount->invalid && (dependencies & pending)) continue;
            pending &= ~(1UL << i);
            rc = (dependencies & failed) ? EPTHNF : mount_system_directory(mount, &attachments[installed]);
            if (rc == E_OK) installed++;
            else {
                failed |= 1UL << i;
                kcprintf("PTOS.INI:%lu: %s mount %s failed (%ld)\n", (unsigned long)mount->line,
                         mount->required ? "required" : "optional", mount->name, (long)rc);
                if (mount->required) { failure = rc; break; }
            }
        }
        if (pending == previous) {
            for (i = 0; i < registry.mount_count; i++) {
                const PTOS_MOUNT_CONFIG *mount = &registry.mounts[i];

                if (!(pending & (1UL << i))) continue;
                kcprintf("PTOS.INI:%lu: mount %s has a cyclic dependency\n",
                         (unsigned long)mount->line, mount->name);
                if (mount->required) failure = ELOOP;
            }
            break;
        }
    }
    if (failure < 0)
        while (installed) xfs_detach_directory(attachments[--installed]);
    return failure;
}

const PTOS_FS_DEFAULTS *binfmt_fs_defaults(BOOL ramfs)
{
    return ramfs ? &registry.ramfs : &registry.fat;
}

static LONG read_header(const char *path, UBYTE *header, DISK_ERROR *error)
{
    PGM_FILE file;
    LONG rc, closed;
    ULONG size = 0;
    rc = DISK_CALL_ERROR(pgm_file_open((char *)path, &file), error);
    if (rc < 0) return rc;
    while (size < BINFMT_HEADER) {
        rc = DISK_CALL_ERROR(pgm_file_read(file, size, header + size, BINFMT_HEADER - size), error);
        if (rc < 0) break;
        if (!rc) break;
        if ((ULONG)rc > BINFMT_HEADER - size) { rc = EPLFMT; break; }
        size += rc;
    }
    closed = pgm_file_close(file, error);
    if (rc < 0) return rc;
    return closed < 0 ? closed : (LONG)size;
}

static BOOL same_path(const char *a, const char *b)
{
    for (;;) {
        int x = (UBYTE)*a++, y = (UBYTE)*b++;
        if (x == '/') x = '\\';
        if (y == '/') y = '\\';
        if (x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if (y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if (x != y) return FALSE;
        if (!x) return TRUE;
    }
}

void binfmt_release_environment(BINFMT_LAUNCH *launch)
{
    release(launch->environment);
    launch->environment = NULL;
    launch->path = NULL;
}

void binfmt_release(BINFMT_LAUNCH *launch)
{
    binfmt_release_environment(launch);
    release(launch->tail);
    launch->tail = NULL;
    release(launch->vector_storage);
    launch->vector_storage = NULL;
    memset(&launch->vectors, 0, sizeof(launch->vectors));
}

LONG binfmt_load_header(char *path, char *tail, char *environment,
                       PGM_REQUIREMENTS *header, PGM_FILE *handle, BINFMT_LAUNCH *launch,
                       BOOL qualify, const DL_START_VECTORS *vectors)
{
    struct redirect_work {
        UBYTE header[BINFMT_HEADER];
        char visited[BINFMT_DEPTH + 1][BINFMT_PATH];
        char options[BINFMT_DEPTH][BINFMT_SHEBANG + 1];
        BINFMT_REDIRECT redirects[BINFMT_DEPTH];
        BINFMT_SELECTION selection;
    } *work = NULL;
    LONG rc;
    DISK_ERROR error = {0};
    unsigned int depth = 0, i;

    memset(launch, 0, sizeof(*launch));
    if (vectors && vectors->argc > PEXECVE_MAX_ENTRIES)
        return ERANGE;
    for (;;) {
        rc = kpgmhdrld_error(path, header, handle, &error);
        if (error.code || rc != EPLFMT || !kpgm_can_interpret()) break;
        if (!work) {
            if (strlen(path) >= BINFMT_PATH) { rc = ERANGE; break; }
            /* Space for a final interpreter name, option/path pairs, the
             * original arguments after argv[0] and the terminator. */
            work = allocate(sizeof(*work) + (vectors ?
                (vectors->argc + 2 * BINFMT_DEPTH + 2) * sizeof(char *) : 0));
            if (!work) { rc = ENSMEM; break; }
            strcpy(work->visited[0], path);
        }
        rc = read_header(path, work->header, &error);
        if (error.code || rc < 0) break;
        rc = binfmt_select(&registry, work->header, rc, &work->selection);
        if (rc) { if (rc > 0) rc = EPLFMT; break; }
        if (!depth && qualify) {
            rc = exec_qualify_path(path, work->visited[0], BINFMT_PATH, &error);
            if (rc < 0 || error.code) break;
        }
        if (depth == BINFMT_DEPTH) { rc = EPLFMT; break; }
        for (i = 0; i <= depth; i++)
            if (same_path(work->selection.interpreter, work->visited[i])) break;
        if (i <= depth) { rc = EPLFMT; break; }
        work->redirects[depth].program = work->visited[depth];
        work->redirects[depth].interpreter = work->visited[depth + 1];
        work->redirects[depth].argument = NULL;
        if (work->selection.has_argument) {
            strcpy(work->options[depth], work->selection.argument);
            work->redirects[depth].argument = work->options[depth];
        }
        strcpy(work->visited[++depth], work->selection.interpreter);
        path = work->visited[depth];
    }
    if (!rc && !error.code && depth && vectors) {
        const char **slots = (const char **)(work + 1);
        ULONG count = 0;

        slots[count++] = path;
        while (depth) {
            const BINFMT_REDIRECT *redirect = &work->redirects[--depth];
            if (redirect->argument)
                slots[count++] = redirect->argument;
            slots[count++] = redirect->program;
        }
        for (i = 1; i < vectors->argc; i++)
            slots[count++] = vectors->argv[i];
        slots[count] = NULL;
        launch->vectors = *vectors;
        launch->vectors.argv = slots;
        launch->vectors.argc = count;
        launch->vectors.original = vectors;
        launch->vector_storage = work;
        work = NULL;
    } else if (!rc && !error.code && depth) {
        /* Apply every prefix to the original argument sequence and emit the
         * compatibility tail/environment once, for the final load only. */
        launch->tail = allocate(128);
        launch->environment = launch->tail ? allocate(BINFMT_ENV_WORK) : NULL;
        if (!launch->environment)
            rc = ENSMEM;
        else
            rc = binfmt_arguments(environment, tail, work->redirects, depth,
                                  launch->environment, launch->tail);
        if (rc)
            pgm_file_close(*handle, &error);
        else {
            char *argv;

            /* The builder always supplies canonical ARGV followed by argv[0].
             * Keep the pathname there so alloc_env() copies it for the loader. */
            for (argv = launch->environment; *argv && strncmp(argv, "ARGV=", 5);
                  argv += strlen(argv) + 1)
                ;
            launch->path = argv + strlen(argv) + 1;
        }
    }
    if (error.code) rc = error.code;
    release(work);
    if (rc) binfmt_release(launch);
    DISK_RETHROW(error);       /* osif() remounts/retries E_CHNG after cleanup */
    return rc;
}
