/*
 * pgtable.c - x86-64 higher-half page table setup
 *
 * Copyright (C) 2025-2026 The pTOS development team.
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

#include "portab.h"
#include "pgtable.h"

#define PTE_PRESENT  0x1ULL
#define PTE_WRITABLE 0x2ULL
#define PTE_USER     0x4ULL    /* ring-3 accessible; must be set at every level, not just the leaf */
#define PTE_PS       0x80ULL   /* 2 MiB (PD) or 1 GiB (PDPT) page, context-dependent */
#define PTE_PWT      0x08ULL
#define PTE_PCD      0x10ULL
#define PTE_PAT_4K   0x80ULL
#define PTE_ADDR_MASK 0xFFFFFFFFFF000ULL
#define PTE_NX       0x8000000000000000ULL /* no-execute leaf; needs EFER_NXE set first, see trap.c */

typedef UQUAD pgentry_t;

/*
 * One PML4, and a small pool of PDPT/PD tables allocated on demand as
 * x86_64_build_page_tables() maps the identity (low) and higher-half
 * windows. The higher-half window always needs exactly one PDPT and one
 * PD, since X86_64_KERNEL_VIRT_BASE is itself both 512 GiB- and 1 GiB-
 * aligned. The identity window normally needs one PDPT and at most two
 * PDs (it can cross one 1 GiB boundary for any span this milestone maps,
 * a few MiB) -- but if this image happened to be loaded within that span
 * of an exact 512 GiB boundary, it would need a second PDPT (and a
 * matching extra PD) too. That is astronomically unlikely on any real or
 * emulated firmware, but pml4_slot_pdpt()/pdpt_slot_pd() below hard-trap
 * rather than silently overrunning the pool if it ever happens, so these
 * sizes also leave room for the runtime framebuffer and process windows.
 */
#define MAX_PDPTS 4
#define MAX_PDS 7

static pgentry_t pml4[512] __attribute__((aligned(4096)));
static pgentry_t pdpts[MAX_PDPTS][512] __attribute__((aligned(4096)));
static pgentry_t pds[MAX_PDS][512] __attribute__((aligned(4096)));
static int next_pdpt;
static int next_pd;

/* One 1 GiB-page PDPT, dedicated to the physical-memory direct map
 * (X86_64_PHYS_MAP_BASE): 512 entries at 1 GiB each reach 512 GiB, ample
 * for anything this port's target hardware/VMs report, without needing a
 * PD/PT level at all -- see x86_64_build_physmap(). */
static pgentry_t physmap_pdpt[512] __attribute__((aligned(4096)));

/* The identity (low) window's bounds, as x86_64_build_page_tables() last
 * set them up -- remembered here (rather than left for each caller to
 * recompute) so phys_addr_of()/x86_64_low_to_high()/
 * x86_64_drop_identity_map() below have a single source of truth for
 * exactly what that window covers. */
static UQUAD identity_low_base;
static UQUAD identity_low_end;
static UQUAD image_phys_start;
static UQUAD image_phys_end;

/*
 * Converts a pointer to this image's own static data -- as a file-static
 * array's address is always computed, i.e. RIP-relative -- into the
 * physical address that belongs in a page-table entry. Such a computation
 * reflects whichever alias is CURRENTLY executing it: this image's actual
 * low load address before the higher-half jump (startup.c), or its high
 * alias after (x86_64_low_to_high()'s own comment has the full story).
 * Runtime framebuffer and process-window mappings extend these tables
 * after the jump, from the higher-half alias.
 */
static UQUAD phys_addr_of(const void *p)
{
    UQUAD addr = (UQUAD)(uintptr_t)p;

    if (addr >= X86_64_KERNEL_VIRT_BASE)
        return addr - X86_64_KERNEL_VIRT_BASE + identity_low_base;
    return addr;
}

/* Returns the PDPT for pml4[pml4_index], allocating one from the pool on
 * first use. Traps (see the MAX_PDPTS comment above) rather than
 * overrunning the pdpts[] pool if the caller ever needs more distinct
 * PML4 slots than provisioned for.
 *
 * Always returns the pool array element directly (a pointer dereferenceable
 * from wherever this is CURRENTLY called from), never a pointer
 * reconstructed from the table entry's stored (always physical, see
 * phys_addr_of()) address: that reconstruction would only be
 * dereferenceable when physical addresses happen to equal virtual ones,
 * true only in the low/identity context. This means a pml4_index whose
 * entry already exists must have been allocated during the SAME low-or-
 * high context as the current call -- true for every caller today (each
 * only ever (re)uses a pml4_index it fully owns within one call), but not
 * proven for all possible future ones.
 */
static pgentry_t *pml4_slot_pdpt(UQUAD pml4_index)
{
    pgentry_t *pdpt;

    if (!(pml4[pml4_index] & PTE_PRESENT)) {
        if (next_pdpt >= MAX_PDPTS)
            __builtin_trap();
        pdpt = pdpts[next_pdpt++];
        pml4[pml4_index] = phys_addr_of(pdpt) | PTE_WRITABLE | PTE_PRESENT;
        return pdpt;
    }
    return pdpts[next_pdpt - 1];
}

/* Returns the PD for pdpt[pdpt_index], allocating one from the pool on
 * first use. Traps (see the MAX_PDPTS comment above) rather than
 * overrunning the pds[] pool if the caller ever needs more distinct PDPT
 * slots than provisioned for. See pml4_slot_pdpt()'s own comment for why
 * this always returns a pool array element directly, and its stated
 * limitation. */
static pgentry_t *pdpt_slot_pd(pgentry_t *pdpt, UQUAD pdpt_index)
{
    pgentry_t *pd;

    if (!(pdpt[pdpt_index] & PTE_PRESENT)) {
        if (next_pd >= MAX_PDS)
            __builtin_trap();
        pd = pds[next_pd++];
        pdpt[pdpt_index] = phys_addr_of(pd) | PTE_WRITABLE | PTE_PRESENT;
        return pd;
    }
    return pds[next_pd - 1];
}

/* Maps one 2 MiB page at virt to phys, walking (and allocating, as
 * needed) the PDPT/PD chain for it -- so a range that happens to cross a
 * 1 GiB (PD) boundary is handled correctly by mapping into two different
 * PD tables, rather than overflowing a single 512-entry PD array. */
static void map_2m_page(UQUAD virt, UQUAD phys)
{
    UQUAD pml4_index = (virt >> 39) & 0x1FF;
    UQUAD pdpt_index = (virt >> 30) & 0x1FF;
    UQUAD pd_index = (virt >> 21) & 0x1FF;
    pgentry_t *pdpt = pml4_slot_pdpt(pml4_index);
    pgentry_t *pd = pdpt_slot_pd(pdpt, pdpt_index);

    pd[pd_index] = phys | PTE_PS | PTE_WRITABLE | PTE_PRESENT;
}

static void map_2m_range(UQUAD virt, UQUAD phys, UQUAD count)
{
    UQUAD i;

    for (i = 0; i < count; i++)
        map_2m_page(virt + i * X86_64_PAGE_2M_SIZE, phys + i * X86_64_PAGE_2M_SIZE);
}

UQUAD x86_64_build_page_tables(UQUAD phys_base, UQUAD span, UQUAD *out_aligned_base)
{
    UQUAD aligned_base = phys_base & ~(X86_64_PAGE_2M_SIZE - 1);
    UQUAD aligned_end = (phys_base + span + X86_64_PAGE_2M_SIZE - 1)
                        & ~(X86_64_PAGE_2M_SIZE - 1);
    UQUAD count = (aligned_end - aligned_base) / X86_64_PAGE_2M_SIZE;

    map_2m_range(aligned_base, aligned_base, count);
    map_2m_range(X86_64_KERNEL_VIRT_BASE, aligned_base, count);

    identity_low_base = aligned_base;
    identity_low_end = aligned_end;
    image_phys_start = phys_base;
    image_phys_end = phys_base + span;

    *out_aligned_base = aligned_base;
    return (UQUAD)(uintptr_t)pml4;
}

BOOL x86_64_kernel_image_phys(const void *buf, ULONG length, UQUAD *phys)
{
    UQUAD va = (uintptr_t)buf;
    UQUAD address;

    if (va < X86_64_KERNEL_VIRT_BASE || !length || !phys)
        return FALSE;
    address = phys_addr_of(buf);
    if (address < image_phys_start || address >= image_phys_end || length > image_phys_end - address)
        return FALSE;
    *phys = address;
    return TRUE;
}

static inline void reload_cr3(void)
{
    UQUAD cr3;

    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile ("mov %0, %%cr3" :: "r"(cr3) : "memory");
}

/*
 * Translates a low (identity-mapped) address to its higher-half virtual
 * counterpart -- the same relationship x86_64_build_page_tables() itself
 * mapped, expressed as X86_64_KERNEL_VIRT_BASE plus the address's offset
 * from the identity window's own (2 MiB-aligned) base. Needed anywhere a
 * pointer gets baked in as compile-time-initialized data rather than
 * computed at runtime: such a pointer is fixed up by the PE loader to
 * this image's low load address (see x86_64_drop_identity_map()'s own
 * comment for why that stays true even for code that only ever runs
 * post-relocation), so it must be translated explicitly wherever it is
 * later read as a live address -- unlike an ordinary RIP-relative
 * pointer computation, which already reflects whatever alias is
 * currently executing (see startup.c's commentary on that distinction).
 * Only valid for addresses inside the window x86_64_build_page_tables()
 * was last told to map.
 */
UQUAD x86_64_low_to_high(UQUAD low_addr)
{
    return X86_64_KERNEL_VIRT_BASE + (low_addr - identity_low_base);
}

/*
 * Removes the identity (low) mapping x86_64_build_page_tables() built,
 * freeing that low canonical address range for #334's future ILP32 user
 * processes (see #343 and #344's address-space-split scope) -- the
 * kernel itself has no further use for it once every low-address pointer
 * baked into its own compile-time data has been translated via
 * x86_64_low_to_high() (idt.c's exception_stub[] jump table and panic.c's
 * vector_names[] string table, at the time this was written -- see their
 * own call sites). Only clears whichever PML4 slot(s) the identity window
 * fell in (ordinarily one; see the MAX_PDPTS comment above for why it
 * could exceptionally be two), leaving the higher-half kernel mapping and
 * the physical-memory direct map (both distinct, non-overlapping PML4
 * slots -- see pgtable.h) untouched. Reloads CR3 to flush the removed
 * translation from the TLB.
 */
void x86_64_drop_identity_map(void)
{
    UQUAD first_index = (identity_low_base >> 39) & 0x1FF;
    UQUAD last_index = ((identity_low_end - 1) >> 39) & 0x1FF;
    UQUAD i;

    for (i = first_index; i <= last_index; i++)
        pml4[i] = 0;

    reload_cr3();
}

/* Extend the kernel page tables after dropping the boot identity map. */
void x86_64_map_kernel_pages(UQUAD virt, UQUAD backing_phys, UQUAD count)
{
    map_2m_range(virt, backing_phys, count);
    reload_cr3();
}

#define BOOT_MMIO_BASE 0xffffff0000000000ULL
#define X86_64_PAT_MSR 0x277U
#define X86_64_PAGE_4K_SIZE 4096ULL
#define BOOT_MMIO_PAGES 512U

static pgentry_t boot_mmio_pdpt[512] __attribute__((aligned(4096)));
static pgentry_t boot_mmio_pd[512] __attribute__((aligned(4096)));
static pgentry_t boot_mmio_pt[BOOT_MMIO_PAGES] __attribute__((aligned(4096)));
static unsigned boot_mmio_used;

volatile void *x86_64_map_boot_mmio(UQUAD phys, UQUAD size)
{
    const unsigned slot = (BOOT_MMIO_BASE >> 39) & 0x1ffU;
    UQUAD offset = phys & (X86_64_PAGE_4K_SIZE - 1);
    UQUAD base = phys - offset;
    unsigned first = boot_mmio_used;
    ULONG lo, hi;
    UQUAD pat, flags;
    unsigned pages;
    unsigned i;

    if (!size || base > PTE_ADDR_MASK || size - 1 > (PTE_ADDR_MASK | 0xfffULL) - phys ||
        size > X86_64_PAGE_4K_SIZE * (BOOT_MMIO_PAGES - first) - offset ||
        first == BOOT_MMIO_PAGES)
        return NULL;

    /* Select a UC PAT entry from the firmware's actual configuration. */
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(X86_64_PAT_MSR));
    pat = ((UQUAD)hi << 32) | lo;
    for (i = 0; i < 8; i++) {
        if (!(pat & 0xffU))
            break;
        pat >>= 8;
    }
    if (i == 8)
        return NULL;
    flags = PTE_PRESENT | PTE_WRITABLE | PTE_NX |
            ((i & 1) ? PTE_PWT : 0) | ((i & 2) ? PTE_PCD : 0) |
            ((i & 4) ? PTE_PAT_4K : 0);

    if (!first) {
        if (pml4[slot] & PTE_PRESENT)
            return NULL;
        boot_mmio_pd[0] = phys_addr_of(boot_mmio_pt) | PTE_PRESENT | PTE_WRITABLE;
        boot_mmio_pdpt[0] = phys_addr_of(boot_mmio_pd) | PTE_PRESENT | PTE_WRITABLE;
        pml4[slot] = phys_addr_of(boot_mmio_pdpt) | PTE_PRESENT | PTE_WRITABLE;
    }
    pages = (offset + size + X86_64_PAGE_4K_SIZE - 1) / X86_64_PAGE_4K_SIZE;
    for (i = 0; i < pages; i++)
        boot_mmio_pt[first + i] = (base + i * X86_64_PAGE_4K_SIZE) | flags;
    boot_mmio_used += pages;
    reload_cr3();

    return (volatile void *)(uintptr_t)(BOOT_MMIO_BASE + first * X86_64_PAGE_4K_SIZE + offset);
}

/*
 * True iff virt is backed by a present mapping in this kernel's own page
 * tables (PML4 -> PDPT -> PD), checked read-only via the physical-memory
 * direct map (X86_64_PHYS_MAP_BASE) rather than pml4_slot_pdpt()/
 * pdpt_slot_pd() above -- those assume an already-present entry belongs
 * to the most-recently allocated pool slot (fine for their own
 * allocating callers, wrong for looking up an arbitrary existing mapping
 * out of order; see their own comments). Never walks past a PD entry:
 * every mapping this file ever builds is a 2 MiB (PD, PTE_PS) or 1 GiB
 * (PDPT, PTE_PS) page, so a PD entry present without PTE_PS (implying a
 * further 4 KiB PT level this file never creates) is treated
 * conservatively as "not confirmed mapped" rather than walked further.
 *
 * Used by panic.c's dump_stack() to avoid dereferencing an interrupted
 * ring-3 caller's own (possibly garbage) RSP: once a real ring-3 fault
 * is reachable (#350), a bad user RSP is a caller-triggerable, ordinary
 * event, not the "something is already catastrophically wrong" case the
 * unconditional raw dump was originally written for -- faulting again
 * partway through printing a diagnostic risks losing the whole panic
 * message to a triple fault instead of just skipping one section of it.
 *
 * Rejects a non-canonical address outright, before ever indexing pml4[]
 * with it: bits 63:39 are masked away by the shift below regardless of
 * whether they are a valid sign-extension of bit 47, so a non-canonical
 * address could otherwise alias whatever pml4[] index its low bits
 * happen to share with a real mapping and be misreported as mapped.
 */
int x86_64_addr_mapped_readable(UQUAD virt)
{
    UQUAD pml4_index = (virt >> 39) & 0x1FF;
    UQUAD pdpt_index = (virt >> 30) & 0x1FF;
    UQUAD pd_index = (virt >> 21) & 0x1FF;
    pgentry_t entry;
    const pgentry_t *table;
    UQUAD canon_check = (UQUAD)(((QUAD)virt << 16) >> 16);

    if (canon_check != virt)
        return 0;

    entry = pml4[pml4_index];
    if (!(entry & PTE_PRESENT))
        return 0;

    table = (const pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + (entry & PTE_ADDR_MASK));
    entry = table[pdpt_index];
    if (!(entry & PTE_PRESENT))
        return 0;
    if (entry & PTE_PS)
        return 1; /* 1 GiB page */

    table = (const pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + (entry & PTE_ADDR_MASK));
    entry = table[pd_index];
    if (!(entry & PTE_PRESENT))
        return 0;
    return (entry & PTE_PS) ? 1 : 0; /* 2 MiB page, else not confirmed */
}

/* CPUID.80000001H:EDX.Page1GB [bit 26] -- support for 1 GiB pages at the
 * PDPT level, which x86_64_build_physmap() relies on. Querying an
 * extended leaf this way is always valid on any CPU already running this
 * code: reaching long mode at all required CPUID.80000001H:EDX.LM to be
 * queried and found set, so leaf 0x80000001 is guaranteed to exist. Real
 * silicon has had this since ~2010 (AMD Barcelona, Intel Westmere), but
 * some conservative default virtual CPU models (e.g. QEMU's "qemu64")
 * still do not advertise it. */
int x86_64_cpu_has_1g_pages(void)
{
    ULONG eax = 0x80000001;
    ULONG ebx, ecx, edx;

    __asm__ volatile ("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx >> 26) & 1;
}

/*
 * See this function's own comment in pgtable.h for the full design
 * rationale; this is just the mechanical part. Written through the
 * physical-memory direct map, exactly like x86_64_addr_mapped_readable()
 * above does for reads -- pml4_phys is a physical address, and there is
 * no guarantee it is (or ever will be) identity-mapped, only that it is
 * reachable at X86_64_PHYS_MAP_BASE + pml4_phys once x86_64_build_physmap()
 * has run, which every caller of this function needs to already be true
 * of anyway (a process address space is meaningless before the kernel's
 * own memory management is up).
 */
void x86_64_new_address_space(UQUAD pml4_phys)
{
    pgentry_t *new_pml4 = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + pml4_phys);
    int i;

    for (i = 0; i < 256; i++)
        new_pml4[i] = 0;
    for (i = 256; i < 512; i++)
        new_pml4[i] = pml4[i];
}

/*
 * Returns the table one level below table[index], allocating and zeroing a
 * fresh physical page for it via alloc_page() if that entry is not present
 * yet. Always walked through the physical-memory direct map rather than a
 * dereferenceable local pointer: unlike pml4_slot_pdpt()/pdpt_slot_pd()
 * above (which only ever build this kernel's own small, statically pooled
 * PDPT/PD tables), table here can itself already be a direct-map alias of
 * an arbitrary process's own page, so unlike those, there is no "current
 * low-or-high context" to reuse -- every level is addressed the same way,
 * physically. Sets PTE_USER (in addition to PTE_PRESENT | PTE_WRITABLE) on
 * a newly created intermediate entry: the effective access a leaf entry
 * grants is the AND of every level's own permission bits down to it, so an
 * intermediate table missing PTE_USER would silently make every ring-3
 * mapping under it inaccessible regardless of what the leaf itself says.
 * Traps if the existing entry is a large (PTE_PS) page: that would mean
 * virt was already mapped at a coarser granularity, which never
 * legitimately happens while populating a fresh per-process address space.
 */
static pgentry_t *user_table_slot(pgentry_t *table, UQUAD index,
                                  UQUAD (*alloc_page)(void *), void *ctx)
{
    pgentry_t entry = table[index];
    UQUAD child_phys;
    pgentry_t *child;
    int i;

    if (entry & PTE_PRESENT) {
        if (entry & PTE_PS)
            __builtin_trap();
        return (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + (entry & PTE_ADDR_MASK));
    }

    child_phys = alloc_page(ctx);
    if (child_phys == X86_64_PGTABLE_NO_PAGE)
        return 0;
    child = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + child_phys);
    for (i = 0; i < 512; i++)
        child[i] = 0;
    table[index] = child_phys | PTE_PRESENT | PTE_WRITABLE | PTE_USER;
    return child;
}

/*
 * See this function's own comment in pgtable.h for the full design
 * rationale; this is just the mechanical part. pml4_phys is one a prior
 * x86_64_new_address_space() call populated (the kernel-shared high half);
 * this only ever touches the low half (slots 0-255), one 4 KiB leaf per
 * call, walking/allocating the PDPT/PD/PT chain for virt as needed via
 * user_table_slot() above.
 */
int x86_64_map_user_page(UQUAD pml4_phys, UQUAD virt, UQUAD phys,
                         int writable, int executable, int user,
                         UQUAD (*alloc_page)(void *), void *ctx)
{
    UQUAD pml4_index = (virt >> 39) & 0x1FF;
    UQUAD pdpt_index = (virt >> 30) & 0x1FF;
    UQUAD pd_index = (virt >> 21) & 0x1FF;
    UQUAD pt_index = (virt >> 12) & 0x1FF;
    pgentry_t *l4 = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + pml4_phys);
    pgentry_t *pdpt, *pd, *pt;
    pgentry_t entry = (phys & PTE_ADDR_MASK) | PTE_PRESENT;

    /* A canonical low-half address only: the high half belongs to the
     * kernel, whose slots new_address_space() copied in. */
    if (virt >= 0x800000000000ULL)
        return -1;

    pdpt = user_table_slot(l4, pml4_index, alloc_page, ctx);
    if (!pdpt)
        return -1;
    pd = user_table_slot(pdpt, pdpt_index, alloc_page, ctx);
    if (!pd)
        return -1;
    pt = user_table_slot(pd, pd_index, alloc_page, ctx);
    if (!pt)
        return -1;

    if (user)
        entry |= PTE_USER;
    if (writable)
        entry |= PTE_WRITABLE;
    if (!executable)
        entry |= PTE_NX;

    pt[pt_index] = entry;
    return 0;
}

static inline UQUAD *user_pte(UQUAD pml4_phys, UQUAD virt, UQUAD *next)
{
    pgentry_t *table = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + pml4_phys);
    UQUAD index[4];
    int level;

    if (next) *next = (virt | 0xfffULL) + 1;
    if (virt >= 0x800000000000ULL)
        return NULL;
    index[0] = (virt >> 39) & 0x1FF;
    index[1] = (virt >> 30) & 0x1FF;
    index[2] = (virt >> 21) & 0x1FF;
    index[3] = (virt >> 12) & 0x1FF;
    for (level = 0; level < 3; level++) {
        pgentry_t entry = table[index[level]];

        if (!(entry & PTE_PRESENT) || (entry & PTE_PS)) {
            if (next) {
                UQUAD span = 1ULL << (39 - 9 * level);
                *next = (virt | (span - 1)) + 1;
            }
            return NULL;
        }
        table = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + (entry & PTE_ADDR_MASK));
    }
    return (UQUAD *)&table[index[3]];
}

UQUAD *x86_64_user_pte(UQUAD pml4_phys, UQUAD virt)
{
    return user_pte(pml4_phys, virt, NULL);
}

UQUAD *x86_64_user_pte_step(UQUAD pml4_phys, UQUAD virt, UQUAD *next)
{
    return user_pte(pml4_phys, virt, next);
}

int x86_64_unmap_user_page(UQUAD pml4_phys, UQUAD virt)
{
    pgentry_t *table = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + pml4_phys);
    UQUAD index[4];
    int level;

    if (virt >= 0x800000000000ULL)
        return -1;
    index[0] = (virt >> 39) & 0x1FF;
    index[1] = (virt >> 30) & 0x1FF;
    index[2] = (virt >> 21) & 0x1FF;
    index[3] = (virt >> 12) & 0x1FF;
    for (level = 0; level < 3; level++) {
        pgentry_t entry = table[index[level]];

        if (!(entry & PTE_PRESENT) || (entry & PTE_PS))
            return -1;
        table = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + (entry & PTE_ADDR_MASK));
    }
    if (!(table[index[3]] & PTE_PRESENT))
        return -1;
    table[index[3]] = 0;
    return 0;
}

/*
 * The framebuffer's low-half 2 MiB mappings are reachable only in ring 0, but
 * ring 0 also runs under a process's CR3 while it services that process's
 * system calls, so every address space has to carry them -- supervisor-only.
 * These two functions let an address space copy such a mapping: the first
 * reads where the kernel maps a 2 MiB-aligned low address, the second makes
 * the same mapping, without PTE_USER, in another PML4's low half.
 */
int x86_64_kernel_low_2m_phys(UQUAD virt, UQUAD *phys)
{
    UQUAD index[3];
    const pgentry_t *table;
    pgentry_t entry;
    int level;

    if (virt >= 0x800000000000ULL)
        return 0;
    index[0] = (virt >> 39) & 0x1FF;
    index[1] = (virt >> 30) & 0x1FF;
    index[2] = (virt >> 21) & 0x1FF;
    table = (const pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + x86_64_kernel_pml4_phys());
    for (level = 0; level < 2; level++) {
        entry = table[index[level]];
        if (!(entry & PTE_PRESENT) || (entry & PTE_PS))
            return 0;
        table = (const pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + (entry & PTE_ADDR_MASK));
    }
    entry = table[index[2]];
    if (!(entry & PTE_PRESENT) || !(entry & PTE_PS))
        return 0;
    *phys = entry & PTE_ADDR_MASK & ~(X86_64_PAGE_2M_SIZE - 1);
    return 1;
}

int x86_64_map_kernel_2m_into(UQUAD pml4_phys, UQUAD virt, UQUAD phys,
                              UQUAD (*alloc_page)(void *), void *ctx)
{
    pgentry_t *l4 = (pgentry_t *)(uintptr_t)(X86_64_PHYS_MAP_BASE + pml4_phys);
    pgentry_t *pdpt, *pd;
    UQUAD pd_index = (virt >> 21) & 0x1FF;

    if (virt >= 0x800000000000ULL || (virt & (X86_64_PAGE_2M_SIZE - 1)) ||
        (phys & (X86_64_PAGE_2M_SIZE - 1)))
        return -1;
    pdpt = user_table_slot(l4, (virt >> 39) & 0x1FF, alloc_page, ctx);
    if (!pdpt)
        return -1;
    pd = user_table_slot(pdpt, (virt >> 30) & 0x1FF, alloc_page, ctx);
    if (!pd)
        return -1;
    if (pd[pd_index] & PTE_PRESENT)
        return -1;
    pd[pd_index] = (phys & PTE_ADDR_MASK) | PTE_PS | PTE_WRITABLE | PTE_NX | PTE_PRESENT;
    return 0;
}

UQUAD x86_64_kernel_pml4_phys(void)
{
    return phys_addr_of(pml4);
}

UQUAD x86_64_read_cr3(void)
{
    UQUAD cr3;

    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    return cr3 & PTE_ADDR_MASK;
}

void x86_64_write_cr3(UQUAD pml4_phys)
{
    __asm__ volatile ("mov %0, %%cr3" :: "r"(pml4_phys) : "memory");
}

void x86_64_build_physmap(UQUAD max_phys)
{
    UQUAD count = (max_phys + X86_64_PAGE_1G_SIZE - 1) / X86_64_PAGE_1G_SIZE;
    UQUAD pml4_index = (X86_64_PHYS_MAP_BASE >> 39) & 0x1FF;
    UQUAD i;

    /* Without 1 GiB page support, the PS bit below is architecturally
     * reserved-must-be-zero at the PDPT level: setting it anyway does not
     * degrade to some smaller page size, it raises #PF with the reserved-
     * bit flag set. There is no PD/PT-level fallback implemented here (see
     * the CPUID comment above for why real hardware is not expected to
     * need one) -- trap loudly rather than silently building a mapping
     * that faults on first use. (The caller, startup.c, already checked
     * this earlier via a clean panic(); this is a second, redundant trap
     * in case this function is ever called from somewhere that skipped
     * that check.) */
    if (!x86_64_cpu_has_1g_pages())
        __builtin_trap();

    /* count can only exceed physmap_pdpt[]'s 512 entries (512 GiB) if
     * max_phys is itself absurd for this port's targets -- trap rather
     * than silently mapping less than promised. */
    if (count > 512)
        __builtin_trap();

    /* Must be a fresh PML4 slot: X86_64_PHYS_MAP_BASE is chosen well clear
     * of both the identity window (low addresses) and X86_64_KERNEL_VIRT_BASE
     * (see pgtable.h), so this can never legitimately collide with an
     * entry x86_64_build_page_tables() already made. */
    if (pml4[pml4_index] & PTE_PRESENT)
        __builtin_trap();

    pml4[pml4_index] = (UQUAD)(uintptr_t)physmap_pdpt | PTE_WRITABLE | PTE_PRESENT;

    for (i = 0; i < count; i++)
        physmap_pdpt[i] = (i * X86_64_PAGE_1G_SIZE) | PTE_PS | PTE_WRITABLE | PTE_PRESENT;

    reload_cr3();
}
