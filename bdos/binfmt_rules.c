/*
 * binfmt_rules.c - bounded PTOS.INI and interpreter-header parsing (#944)
 * Copyright (C) 2026 The pTOS development team.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifdef BINFMT_HOST_TEST
#include <string.h>
#else
#include "emutos.h"
#include "string.h"
#endif
#include "binfmt.h"
#include "gemerror.h"

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

static BOOL equal(const char *a, const char *b)
{
    while (*a && lower((UBYTE)*a) == lower((UBYTE)*b)) {
        a++;
        b++;
    }
    return lower((UBYTE)*a) == lower((UBYTE)*b);
}

static BOOL space(int c)
{
    return c == ' ' || c == '\t';
}

static BOOL has_nul(const UBYTE *bytes, ULONG length)
{
    ULONG i;
    for (i = 0; i < length; i++) if (!bytes[i]) return TRUE;
    return FALSE;
}

static char *trim(char *s)
{
    char *end;
    while (space(*s)) s++;
    end = s + strlen(s);
    while (end > s && space(end[-1])) end--;
    *end = 0;
    return s;
}

static void diagnostic(BINFMT_PARSER *p, ULONG line, const char *message)
{
    if (p->diagnostic) p->diagnostic(line, message, p->argument);
}

static void invalid(BINFMT_PARSER *p, ULONG line, const char *message)
{
    if (p->current) p->current->valid = FALSE;
    if (p->mount) p->mount->invalid = TRUE;
    diagnostic(p, line, message);
}

LONG binfmt_absolute(WORD rootdrive, const char *path, char *result)
{
    ULONG prefix = 0, i, length = strlen(path);
    if (path[0] == '/' || path[0] == '\\') {
        if (rootdrive < 0 || rootdrive >= 26) return EPLFMT;
        result[0] = 'A' + rootdrive;
        result[1] = ':';
        prefix = 2;
    } else if (!length || lower((UBYTE)path[0]) < 'a' || lower((UBYTE)path[0]) > 'z' ||
               path[1] != ':' || (path[2] != '/' && path[2] != '\\')) {
        return EPLFMT;
    }
    if (length >= BINFMT_INTERPRETER - prefix) return ERANGE;
    for (i = 0; i <= length; i++) result[prefix + i] = path[i] == '/' ? '\\' : path[i];
    return E_OK;
}

void binfmt_parser_init(BINFMT_PARSER *p, BINFMT_REGISTRY *registry,
                       WORD rootdrive, BINFMT_DIAGNOSTIC report, void *argument)
{
    memset(registry, 0, sizeof(*registry));
    registry->rootdrive = rootdrive;
    memset(p, 0, sizeof(*p));
    p->registry = registry;
    p->diagnostic = report;
    p->argument = argument;
}

enum { KEY_ENABLED = 1, KEY_OFFSET = 2, KEY_MAGIC = 4, KEY_MASK = 8, KEY_INTERPRETER = 16 };

void binfmt_config_end(BINFMT_PARSER *p)
{
    BINFMT_RULE *r = p->current;
    PTOS_MOUNT_CONFIG *mount = p->mount;

    if (mount) {
        if (!mount->target[0] || (!mount->source[0] && mount->type != XFS_JUNCTION_DEVFS &&
                                   mount->type != XFS_JUNCTION_RAMFS))
            invalid(p, p->section_line, "mount requires target and source");
        p->mount = NULL;
    }
    if (!r) return;
    if ((r->seen & (KEY_MAGIC | KEY_INTERPRETER)) != (KEY_MAGIC | KEY_INTERPRETER))
        invalid(p, p->section_line, "handler requires magic and interpreter");
    if ((r->seen & KEY_MASK) && r->mask_length != r->length)
        invalid(p, p->section_line, "mask length differs from magic");
    if (r->offset > BINFMT_HEADER || r->length > BINFMT_HEADER - r->offset)
        invalid(p, p->section_line, "match extends beyond header limit");
    if (!(r->seen & KEY_MASK)) memset(r->mask, 0xff, sizeof(r->mask));
    p->current = NULL;
}

static int hex(int c)
{
    c = lower(c);
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static BOOL bytes(const char *s, UBYTE *out, UWORD *count)
{
    ULONG n = strlen(s), i;
    if (!n || (n & 1) || n > BINFMT_MAGIC * 2) return FALSE;
    for (i = 0; i < n; i += 2) {
        int a = hex((UBYTE)s[i]), b = hex((UBYTE)s[i + 1]);
        if (a < 0 || b < 0) return FALSE;
        out[i / 2] = (a << 4) | b;
    }
    *count = n / 2;
    return TRUE;
}

static BOOL number_base(const char *s, ULONG base, ULONG *out)
{
    ULONG value = 0;
    if (!*s) return FALSE;
    while (*s) {
        int digit = hex((UBYTE)*s++);
        if (digit < 0 || (ULONG)digit >= base || value > (0xffffffffUL - digit) / base) return FALSE;
        value = value * base + digit;
    }
    *out = value;
    return TRUE;
}

static BOOL number(const char *s, ULONG *out)
{
    if (s[0] == '0' && lower((UBYTE)s[1]) == 'x')
        return number_base(s + 2, 16, out);
    return number_base(s, 10, out);
}

enum { INI_OTHER = 1, INI_BINFMT, INI_FAT, INI_RAMFS, INI_FILESYSTEM, INI_MOUNT };

static BOOL root_uuid(const char *s, UBYTE uuid[16])
{
    unsigned i;
    UBYTE bits = 0;

    if (strlen(s) != 41 || lower(s[0]) != 'u' || lower(s[1]) != 'u' ||
        lower(s[2]) != 'i' || lower(s[3]) != 'd' || s[4] != ':')
        return FALSE;
    s += 5;
    for (i = 0; i < 16; i++, s += 2) {
        int hi, lo;

        if ((i == 4 || i == 6 || i == 8 || i == 10) && *s++ != '-')
            return FALSE;
        hi = hex((UBYTE)s[0]);
        lo = hex((UBYTE)s[1]);
        if (hi < 0 || lo < 0)
            return FALSE;
        uuid[i] = (hi << 4) | lo;
        bits |= uuid[i];
    }
    return bits != 0;
}

/* Mount dependency paths have a canonical drive, separator and component
 * spelling. Reject parent components instead of rewriting across a symlink. */
static BOOL mount_path(const char *path, char *out, BOOL target)
{
    char *start = out;
    int drive = lower((UBYTE)path[0]);

    if (drive < 'a' || drive > 'z' || path[1] != ':' ||
        (path[2] != '/' && path[2] != '\\') || (target && drive != 'u'))
        return FALSE;
    *out++ = drive - 'a' + 'A';
    *out++ = ':';
    path += 2;
    while (*path) {
        const char *component;
        size_t length;

        while (*path == '/' || *path == '\\') path++;
        if (!*path) break;
        component = path;
        while (*path && *path != '/' && *path != '\\') {
            if ((UBYTE)*path < ' ' || strchr(":*?", *path)) return FALSE;
            path++;
        }
        length = path - component;
        if (length == 1 && component[0] == '.') continue;
        if (length == 2 && component[0] == '.' && component[1] == '.') return FALSE;
        if (out - start + length + 1 >= BINFMT_INTERPRETER) return FALSE;
        *out++ = '/';
        memcpy(out, component, length);
        out += length;
    }
    if (out == start + 2) {
        if (target) return FALSE;
        *out++ = '/';
    }
    *out = 0;
    return TRUE;
}

static BOOL mount_options(PTOS_MOUNT_CONFIG *mount, char *value)
{
    BOOL access_seen = FALSE;
    size_t used = 0;

    for (;;) {
        char *next = strchr(value, ',');
        size_t length;

        if (next) *next++ = 0;
        value = trim(value);
        if (!*value) return FALSE;
        if (equal(value, "ro") || equal(value, "rw")) {
            if (access_seen) return FALSE;
            access_seen = TRUE;
            mount->readonly = equal(value, "ro");
        } else {
            /* These policies require VFS enforcement across all providers. */
            if (equal(value, "noexec") || equal(value, "noatime")) return FALSE;
            length = strlen(value);
            if (used + (used != 0) + length >= sizeof(mount->options)) return FALSE;
            if (used) mount->options[used++] = ',';
            memcpy(mount->options + used, value, length + 1);
            used += length;
        }
        if (!next) return TRUE;
        value = next;
    }
}

static void mount_setting(BINFMT_PARSER *p, char *line, ULONG number)
{
    static const char *const keys[] = { "source", "target", "type", "options", "required" };
    static const char *const types[] = { "auto", "devfs", "ramfs", "volumefs", "ext2", "fat" };
    PTOS_MOUNT_CONFIG *mount = p->mount;
    char *value = strchr(line, '='), *key;
    unsigned i, type;

    if (!value) { invalid(p, number, "expected mount key = value"); return; }
    *value++ = 0;
    key = trim(line);
    value = trim(value);
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (equal(key, keys[i])) break;
    if (i == sizeof(keys) / sizeof(keys[0])) { invalid(p, number, "unknown mount key"); return; }
    if (mount->seen & (1U << i)) { invalid(p, number, "duplicate mount key"); return; }
    mount->seen |= 1U << i;
    switch (i) {
    case 0:
        if (equal(value, "BOOT") || equal(value, "ROOT") || root_uuid(value, mount->uuid)) {
            mount->by_uuid = !equal(value, "BOOT") && !equal(value, "ROOT");
            strcpy(mount->source, value);
        } else if (!mount_path(value, mount->source, FALSE))
            invalid(p, number, "invalid mount source");
        break;
    case 1:
        if (!mount_path(value, mount->target, TRUE)) {
            mount->target[0] = 0;
            invalid(p, number, "mount target must name a directory under U:");
        }
        break;
    case 2:
        for (type = 0; type < sizeof(types) / sizeof(types[0]); type++)
            if (equal(value, types[type])) break;
        if (type == sizeof(types) / sizeof(types[0])) invalid(p, number, "unsupported filesystem type");
        else mount->type = type;
        break;
    case 3:
        if (!mount_options(mount, value)) invalid(p, number, "invalid or unsupported mount options");
        break;
    case 4:
        if (!equal(value, "yes") && !equal(value, "no")) invalid(p, number, "required must be yes or no");
        else mount->required = equal(value, "yes");
        break;
    }
}

static BOOL section_name(const char *name)
{
    if (!*name || strlen(name) >= BINFMT_NAME) return FALSE;
    for (; *name; name++) {
        int c = lower((UBYTE)*name);

        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return FALSE;
    }
    return TRUE;
}

static void mount_section(BINFMT_PARSER *p, const char *name, ULONG line)
{
    BINFMT_REGISTRY *registry = p->registry;
    unsigned i;
    const char *error = NULL;

    if (!section_name(name)) error = "invalid mount name";
    else if (registry->mount_count == XFS_JUNCTION_LIMIT) error = "too many mount sections";
    else for (i = 0; i < registry->mount_count; i++)
        if (equal(name, registry->mounts[i].name)) { error = "duplicate mount section"; break; }
    if (error) {
        registry->mounts_invalid = TRUE;
        diagnostic(p, line, error);
        return;
    }
    p->mount = &registry->mounts[registry->mount_count++];
    strcpy(p->mount->name, name);
    p->mount->line = p->section_line = line;
    p->mount->required = TRUE;
    p->section = INI_MOUNT;
}

static void root_setting(BINFMT_PARSER *p, char *line, ULONG lineno)
{
    PTOS_ROOT_CONFIG *root = &p->registry->root;
    char *value = strchr(line, '='), *key;

    if (value) {
        *value++ = 0;
        key = trim(line);
        value = trim(value);
        if (equal(key, "fsroot")) {
            if (!root->specified && root_uuid(value,root->uuid)) {
                root->specified = TRUE;
                return;
            }
        } else if (equal(key, "root_fallback")) {
            if (!root->fallback_seen && (equal(value,"boot") || equal(value,"none"))) {
                root->fallback_seen = TRUE;
                root->fallback = equal(value,"boot");
                return;
            }
        } else {
            root->invalid = TRUE;
            diagnostic(p,lineno,"unknown root filesystem setting");
            return;
        }
    }
    root->invalid = TRUE;
    diagnostic(p,lineno,"invalid or duplicate root filesystem setting");
}

static void filesystem_setting(BINFMT_PARSER *p, char *line, ULONG lineno)
{
    BOOL ramfs = p->section == INI_RAMFS;
    PTOS_FS_DEFAULTS *defaults = ramfs ? &p->registry->ramfs : &p->registry->fat;
    char *value = strchr(line, '='), *key;
    UWORD *field, bit, limit;
    ULONG result, base = 8;

    if (!value) { diagnostic(p, lineno, "expected key = value"); return; }
    *value++ = 0;
    key = trim(line);
    value = trim(value);
    if (equal(key, "uid")) {
        field = &defaults->uid; bit = FS_DEFAULT_UID; limit = 0xffff; base = 10;
    } else if (equal(key, "gid")) {
        field = &defaults->gid; bit = FS_DEFAULT_GID; limit = 0xffff; base = 10;
    } else if (equal(key, "file_mode")) {
        field = &defaults->file_mode; bit = FS_DEFAULT_FILE_MODE; limit = 0777;
    } else if (equal(key, "dir_mode")) {
        field = &defaults->dir_mode; bit = FS_DEFAULT_DIR_MODE; limit = ramfs ? 03777 : 01777;
    } else if (ramfs && equal(key, "root_mode")) {
        field = &defaults->root_mode; bit = FS_DEFAULT_ROOT_MODE; limit = 03777;
    } else {
        diagnostic(p, lineno, "unknown filesystem setting");
        return;
    }
    if (defaults->present & bit) {
        diagnostic(p, lineno, "duplicate filesystem setting");
        return;
    }
    if (!number_base(value, base, &result) || result > limit) {
        diagnostic(p, lineno, "invalid filesystem ID or mode");
        return;
    }
    *field = result;
    defaults->present |= bit;
}

static void section(BINFMT_PARSER *p, char *s, ULONG line)
{
    char *name, *end;
    ULONG i, n;
    BINFMT_RULE *r;
    binfmt_config_end(p);
    p->section = -1;       /* a bad header never reuses the preceding section */
    p->key_count = 0;
    end = strchr(s, ']');
    if (!end || *trim(end + 1)) {
        p->registry->root.invalid = TRUE;
        diagnostic(p, line, "malformed section header");
        return;
    }
    *end = 0;
    name = trim(s + 1);
    n = strlen(name);
    if (!n) {
        p->registry->root.invalid = TRUE;
        diagnostic(p, line, "empty section name");
        return;
    }
    if (equal(name,"filesystem")) {
        p->section = INI_FILESYSTEM;
        return;
    }
    if (equal(name, "fat") || equal(name, "ramfs")) {
        p->section = equal(name, "fat") ? INI_FAT : INI_RAMFS;
        return;
    }
    if (n >= 6 && lower(name[0]) == 'm' && lower(name[1]) == 'o' && lower(name[2]) == 'u' &&
        lower(name[3]) == 'n' && lower(name[4]) == 't' && name[5] == ':') {
        mount_section(p, name + 6, line);
        return;
    }
    if (n < 7 || lower(name[0]) != 'b' || lower(name[1]) != 'i' || lower(name[2]) != 'n' ||
        lower(name[3]) != 'f' || lower(name[4]) != 'm' || lower(name[5]) != 't' || name[6] != '.') {
        p->section = INI_OTHER;
        return;
    }
    name += 7;
    if (!section_name(name)) { diagnostic(p, line, "invalid handler name"); return; }
    for (i = 0; i < p->registry->count; i++)
        if (equal(name, p->registry->rules[i].name)) {
            diagnostic(p, line, "duplicate handler name"); return;
        }
    if (p->registry->count == BINFMT_RULES) { diagnostic(p, line, "too many handlers"); return; }
    r = &p->registry->rules[p->registry->count++];
    strcpy(r->name, name);
    r->enabled = r->valid = TRUE;
    p->current = r;
    p->section = INI_BINFMT;
    p->section_line = line;
}

void binfmt_config_line(BINFMT_PARSER *p, char *line, ULONG length, BOOL overlong, ULONG lineno)
{
    char *s, *value, *key;
    BINFMT_RULE *r;
    int i;
    if (length && line[length - 1] == '\r') line[--length] = 0;
    overlong = overlong || length > BINFMT_LINE;
    s = line;
    while (space(*s)) s++;
    if (overlong || has_nul((const UBYTE *)line, length)) {
        if (p->section == INI_FILESYSTEM || *s == '[') p->registry->root.invalid = TRUE;
        if (*s == '[') { binfmt_config_end(p); p->section = -1; }
        else if (p->mount) p->mount->invalid = TRUE;
        invalid(p, lineno, overlong ? "line too long" : "NUL byte in configuration");
        return;
    }
    s = trim(s);
    if (!*s || *s == ';' || *s == '#') return;
    if (*s == '[') { section(p, s, lineno); return; }
    if (p->section == INI_OTHER) return;
    if (p->section == INI_MOUNT) {
        mount_setting(p, s, lineno);
        return;
    }
    if (p->section == INI_FILESYSTEM) {
        root_setting(p,s,lineno);
        return;
    }
    if (p->section == INI_FAT || p->section == INI_RAMFS) {
        filesystem_setting(p, s, lineno);
        return;
    }
    if (p->section != INI_BINFMT || !p->current) { diagnostic(p, lineno, "setting outside a section"); return; }
    r = p->current;
    value = strchr(s, '=');
    if (!value) { invalid(p, lineno, "expected key = value"); return; }
    *value++ = 0;
    key = trim(s); value = trim(value);
    if (!*key || strlen(key) >= BINFMT_KEY || p->key_count == BINFMT_KEYS) {
        invalid(p, lineno, "invalid or excessive handler keys"); return;
    }
    for (i = 0; i < p->key_count; i++)
        if (equal(key, p->keys[i])) { invalid(p, lineno, "duplicate handler key"); return; }
    strcpy(p->keys[p->key_count++], key);
    if (equal(key, "enabled")) {
        r->seen |= KEY_ENABLED;
        if (!equal(value, "true") && !equal(value, "false")) invalid(p, lineno, "enabled must be true or false");
        else r->enabled = equal(value, "true");
    } else if (equal(key, "offset")) {
        r->seen |= KEY_OFFSET;
        if (!number(value, &r->offset)) invalid(p, lineno, "invalid or overflowing offset");
    } else if (equal(key, "magic")) {
        r->seen |= KEY_MAGIC;
        if (!bytes(value, r->magic, &r->length)) invalid(p, lineno, "invalid magic bytes");
    } else if (equal(key, "mask")) {
        r->seen |= KEY_MASK;
        if (!bytes(value, r->mask, &r->mask_length)) invalid(p, lineno, "invalid mask bytes");
    } else if (equal(key, "interpreter")) {
        r->seen |= KEY_INTERPRETER;
        if (binfmt_absolute(p->registry->rootdrive, value, r->interpreter)) invalid(p, lineno, "interpreter must be a bounded absolute path");
    } else diagnostic(p, lineno, "unknown handler key");
}

static LONG shebang(const BINFMT_REGISTRY *r, const UBYTE *data, ULONG length, BINFMT_SELECTION *out)
{
    ULONG n = 0, start, end;
    char path[BINFMT_SHEBANG + 1];
    while (n < length && data[n] != '\n') n++;
    if (n > BINFMT_SHEBANG && !(n == BINFMT_SHEBANG + 1 && data[n - 1] == '\r')) return EPLFMT;
    if (n && data[n - 1] == '\r') n--;
    if (has_nul(data, n)) return EPLFMT;
    start = 2;
    while (start < n && space(data[start])) start++;
    end = start;
    while (end < n && !space(data[end])) end++;
    if (end == start) return EPLFMT;
    memcpy(path, data + start, end - start); path[end - start] = 0;
    if (binfmt_absolute(r->rootdrive, path, out->interpreter)) return EPLFMT;
    while (end < n && space(data[end])) end++;
    while (n > end && space(data[n - 1])) n--;
    out->has_argument = n > end;
    memcpy(out->argument, data + end, n - end); out->argument[n - end] = 0;
    return E_OK;
}

LONG binfmt_select(const BINFMT_REGISTRY *r, const UBYTE *data, ULONG length, BINFMT_SELECTION *out)
{
    UWORD i, j;
    memset(out, 0, sizeof(*out));
    if (length >= 2 && data[0] == '#' && data[1] == '!') return shebang(r, data, length, out);
    for (i = 0; i < r->count; i++) {
        const BINFMT_RULE *rule = &r->rules[i];
        if (!rule->valid || !rule->enabled || rule->offset > length || rule->length > length - rule->offset) continue;
        for (j = 0; j < rule->length; j++)
            if ((data[rule->offset + j] & rule->mask[j]) != (rule->magic[j] & rule->mask[j])) break;
        if (j != rule->length) continue;
        strcpy(out->interpreter, rule->interpreter);
        return E_OK;
    }
    return 1;                       /* no interpreter selected */
}
