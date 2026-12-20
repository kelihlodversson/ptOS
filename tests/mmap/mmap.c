/*
 * mmap.c - regression test for Mmap(), Munmap() and Mprot() (doc/mmap.txt)
 *
 * Private anonymous and file-backed mappings, their permissions, and the
 * memory a process gets as it touches it (stack and Malloc()), where processes
 * have address spaces of their own and the feature is built in.  Elsewhere the
 * suite passes without testing anything.
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

#include "test.h"
#include <mint/osbind.h>
#include <mint/mintbind.h>

#include "include/mmapcall.h"

#define MAP_FIXED           0x10
#define PTOS_MMAP_BASE      0x01000000UL
#define PTOS_MMAP_LIMIT     0x0f000000UL

#define EINVFN      (-32L)
#define EACCDN      (-36L)
#define EIMBA       (-40L)
#define EINVAL      (-25L)
#define EOPNOTSUPP  (-307L)

#define PAGE        MM_PAGE
#define FIXTURE     "C:\\RUNTESTS.TOS"

static long mmap_anon(long hint, long length, long prot)
{
    return sys6(GEMDOS_MMAP, hint, length, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1L, 0L);
}

static long munmap(long address, long length)
{
    return sys6(GEMDOS_MUNMAP, address, length, 0L, 0L, 0L, 0L);
}

static long mprot(long address, long length, long prot)
{
    return sys6(GEMDOS_MPROT, address, length, prot, 0L, 0L, 0L);
}

/* may the process read (mode 1) or write (mode 0) the range? */
static int accessible(long address, long length, int mode)
{
    return Maccess((void *)address, length, mode) == 0;
}

/* stack: a frame of 16 KiB that is written on each of 32 levels (512 KiB) */
#if !(defined(__m68k__) && defined(TEST_IS_PRG))
static long deep(int level)
{
    volatile char frame[16384];
    long sum;
    int i;

    for (i = 0; i < (int)sizeof(frame); i += 4096)
        frame[i] = (char)(level + i);
    sum = frame[0];
    if (level > 0)
        sum += deep(level - 1);
    return sum + frame[4096];           /* (read after the call: the frame stays) */
}
#endif

static void test_anonymous(void)
{
    volatile unsigned char *p;
    long m, n, i;

    m = mmap_anon(0L, 3 * PAGE, PROT_READ | PROT_WRITE);
    ptest_assert_msg(m > 0 && !(m & (PAGE - 1)), "Mmap(anonymous) failed");
    if (m <= 0)
        return;
    ptest_assert_msg(m >= (long)PTOS_MMAP_BASE && m + 3 * PAGE <= (long)PTOS_MMAP_LIMIT,
                     "the mapping is outside the mapping window");
    p = (volatile unsigned char *)m;

    /* untouched memory reads as zeros, and is writable */
    for (i = 0; i < 3; i++)
        ptest_assert_msg(p[i * PAGE] == 0 && p[i * PAGE + PAGE - 1] == 0,
                         "a new mapping is not zero-filled");
    for (i = 0; i < 3 * PAGE; i++)
        p[i] = (unsigned char)(i * 7 + 1);
    for (i = 0; i < 3 * PAGE; i++)
        if (p[i] != (unsigned char)(i * 7 + 1))
        {
            ptest_fail("a written mapping does not read back");
            break;
        }

    /* the middle page read-only: it keeps its contents, and cannot be written */
    ptest_assert_msg(mprot(m + PAGE, PAGE, PROT_READ) == 0, "Mprot(read) failed");
    ptest_assert_msg(accessible(m + PAGE, PAGE, 1), "a read-only page cannot be read");
    ptest_assert_msg(!accessible(m + PAGE, PAGE, 0), "a read-only page can be written");
    ptest_assert_msg(accessible(m, PAGE, 0) && accessible(m + 2 * PAGE, PAGE, 0),
                     "the pages around it lost their write access");
    ptest_assert_msg(p[PAGE] == (unsigned char)(PAGE * 7 + 1), "Mprot changed the contents");
    ptest_assert_msg(mprot(m + PAGE, PAGE, PROT_READ | PROT_WRITE) == 0, "Mprot(read/write) failed");
    ptest_assert_msg(accessible(m + PAGE, PAGE, 0), "the page did not become writable again");

    /* no page both writes and executes */
    ptest_assert_msg(mprot(m, PAGE, PROT_WRITE | PROT_EXEC) == EACCDN, "Mprot(W|X) was not refused");
    ptest_assert_msg(mprot(m + 1, PAGE, PROT_READ) == EINVAL, "Mprot(unaligned) was not refused");
    ptest_assert_msg(mprot(m, PAGE, 8) == EINVAL, "Mprot(unknown bit) was not refused");

    /* unmapping the middle page splits the mapping */
    ptest_assert_msg(munmap(m + PAGE, PAGE) == 0, "Munmap(middle page) failed");
    ptest_assert_msg(!accessible(m + PAGE, 1, 1), "an unmapped page is still there");
    ptest_assert_msg(accessible(m, PAGE, 0) && accessible(m + 2 * PAGE, PAGE, 0),
                     "Munmap took the neighbours with it");
    ptest_assert_msg(p[0] == 1 && p[2 * PAGE] == (unsigned char)(2 * PAGE * 7 + 1),
                     "Munmap changed the neighbours");
    ptest_assert_msg(munmap(m, 3 * PAGE) == 0, "Munmap(rest) failed");
    ptest_assert_msg(!accessible(m, 1, 1) && !accessible(m + 2 * PAGE, 1, 1), "memory is left after Munmap");

    /* a new mapping is fresh zeros, even where the old one was */
    n = mmap_anon(m, 3 * PAGE, PROT_READ | PROT_WRITE);
    ptest_assert_msg(n > 0, "Mmap(again) failed");
    if (n > 0)
    {
        p = (volatile unsigned char *)n;
        for (i = 0; i < 3 * PAGE; i += 64)
            if (p[i])
            {
                ptest_fail("memory of an earlier mapping was not cleared");
                break;
            }
        munmap(n, 3 * PAGE);
    }
}

/*
 * Stores of each width into pages nobody has touched: the first store faults,
 * and the CPU may have to finish it itself (the 68040 keeps the write in the
 * frame of the fault).  Every offset in a longword.
 */
static void test_first_stores(void)
{
    volatile unsigned char *b;
    long m, i;

    m = mmap_anon(0L, 8 * PAGE, PROT_READ | PROT_WRITE);
    ptest_assert_msg(m > 0, "Mmap(for the first stores) failed");
    if (m <= 0)
        return;
    b = (volatile unsigned char *)m;

    for (i = 0; i < 4; i++)             /* bytes: one page each, offsets 0-3 */
        b[i * PAGE + i] = (unsigned char)(0x11 * (i + 1));
    for (i = 0; i < 4; i++)
        ptest_assert_msg(b[i * PAGE + i] == (unsigned char)(0x11 * (i + 1)) && b[i * PAGE + i + 1] == 0,
                         "a byte stored into a new page is wrong");
    for (i = 0; i < 2; i++)             /* words at offsets 0 and 2 */
        *(volatile unsigned short *)(b + (4 + i) * PAGE + i * 2) = (unsigned short)(0xa1b2 + i);
    for (i = 0; i < 2; i++)
        ptest_assert_msg(*(volatile unsigned short *)(b + (4 + i) * PAGE + i * 2) == (unsigned short)(0xa1b2 + i) &&
                         b[(4 + i) * PAGE + i * 2 + 2] == 0, "a word stored into a new page is wrong");
    *(volatile unsigned long *)(b + 6 * PAGE + 4) = 0x01020304UL;
    ptest_assert_msg(*(volatile unsigned long *)(b + 6 * PAGE + 4) == 0x01020304UL && b[6 * PAGE + 3] == 0 &&
                     b[6 * PAGE + 8] == 0, "a longword stored into a new page is wrong");
    munmap(m, 8 * PAGE);
}

#if defined(__mc68000__) && !defined(TEST_NO_CROSSING)
/*
 * A longword at an odd address across the boundary of two pages, as the very
 * first access: a store when neither page is there, a load when only the first
 * is (the second must come in, though the CPU may report the first).  Each
 * round has a mapping of its own.
 */
static void test_crossing_accesses(void)
{
    long m, k;

    for (k = 1; k < 4; k++)
    {
        volatile unsigned char *b;
        unsigned long v;

        m = mmap_anon(0L, 2 * PAGE, PROT_READ | PROT_WRITE);
        ptest_assert_msg(m > 0, "Mmap(for a crossing store) failed");
        if (m <= 0)
            return;
        b = (volatile unsigned char *)m;
        *(volatile unsigned long *)(b + PAGE - 4 + k) = 0x0a0b0c0dUL + (unsigned long)k;
        ptest_assert_msg(*(volatile unsigned long *)(b + PAGE - 4 + k) == 0x0a0b0c0dUL + (unsigned long)k &&
                         b[PAGE - 5 + k] == 0 && b[PAGE + k] == 0,
                         "a longword stored across two new pages is wrong");
        munmap(m, 2 * PAGE);

        m = mmap_anon(0L, 2 * PAGE, PROT_READ | PROT_WRITE);
        ptest_assert_msg(m > 0, "Mmap(for a crossing load) failed");
        if (m <= 0)
            return;
        b = (volatile unsigned char *)m;
        b[0] = 1;                       /* the first page is there, the second is not */
        v = *(volatile unsigned long *)(b + PAGE - 4 + k);
        ptest_assert_msg(v == 0UL, "a longword read across a new page is wrong");
        munmap(m, 2 * PAGE);
    }
}
#endif

static void test_reservations(void)
{
    volatile unsigned char *p;
    long m, n;

    /* PROT_NONE costs nothing and holds the address space until it is enabled */
    m = mmap_anon(0L, 4 * PAGE, PROT_NONE);
    ptest_assert_msg(m > 0, "Mmap(PROT_NONE) failed");
    if (m <= 0)
        return;
    ptest_assert_msg(!accessible(m, 1, 1), "a PROT_NONE mapping can be read");
    ptest_assert_msg(mprot(m, 4 * PAGE, PROT_READ | PROT_WRITE) == 0, "Mprot(enable) failed");
    p = (volatile unsigned char *)m;
    p[3 * PAGE + 5] = 0x5a;
    ptest_assert_msg(p[3 * PAGE + 5] == 0x5a && p[0] == 0, "a page enabled after the reservation misbehaves");

    /* holes in the range, and the exact address of another mapping */
    ptest_assert_msg(mprot(m, 5 * PAGE, PROT_READ) == EIMBA, "Mprot over a hole was not refused");
    ptest_assert_msg(accessible(m, 4 * PAGE, 0), "a refused Mprot changed permissions");
    n = sys6(GEMDOS_MMAP, m, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1L, 0L);
    ptest_assert_msg(n == EACCDN, "MAP_FIXED_NOREPLACE replaced a mapping");

    /* the arguments that make no sense */
    ptest_assert_msg(mmap_anon(0L, 0L, PROT_READ) == EINVAL, "Mmap(length 0) was not refused");
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0L, PAGE, PROT_READ, MAP_SHARED | MAP_ANONYMOUS, -1L, 0L) == EOPNOTSUPP,
                     "MAP_SHARED was not refused");
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0L, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1L, 0L)
                     == EOPNOTSUPP, "MAP_FIXED was not refused");
    ptest_assert_msg(mmap_anon(0L, PAGE, PROT_WRITE | PROT_EXEC) == EACCDN, "Mmap(W|X) was not refused");
    ptest_assert_msg(mmap_anon(0L, 0x7fffffffL, PROT_READ) < 0, "an enormous Mmap succeeded");
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0L, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1L, PAGE) == EINVAL,
                     "Mmap(anonymous, offset) was not refused");

    munmap(m, 4 * PAGE);
}

/* Exact placement below the usual automatic allocation range. */
static void test_low_window(void)
{
    const long flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE;
    long address;
    long hint = mmap_anon(0x5000, PAGE, PROT_READ);

    ptest_assert_msg(hint >= 0x10000, "low hint changed automatic placement");
    if (hint > 0) munmap(hint, PAGE);
    address = sys6(GEMDOS_MMAP, 0x5000, 2 * PAGE, PROT_READ | PROT_WRITE, flags, -1, 0);
    ptest_assert_msg(address == 0x5000, "could not reserve low private pages");
    if (address != 0x5000) return;
    *(volatile unsigned char *)0x5f00 = 42;
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0x5000, PAGE, PROT_READ, flags, -1, 0) == EACCDN &&
                     *(volatile unsigned char *)0x5f00 == 42, "exact collision changed low mapping");
    ptest_assert_msg(mprot(0x6000, PAGE, PROT_READ | PROT_EXEC) == 0, "low TEXT permission change");
    ptest_assert_msg(munmap(address, 2 * PAGE) == 0, "low reservation release");
}

static void check_low_io(long flags)
{
    static const char scratch[] = "C:\\MAPZERO.$$$";
    unsigned short expected;
    long fd = Fopen(FIXTURE, 0);

    ptest_assert_msg(fd >= 0, "could not open low-page I/O fixture");
    if (fd < 0) return;
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0, PAGE, PROT_READ, flags & ~MAP_ANONYMOUS, fd, 0) == EINVAL,
                     "exact mapping accepted file backing at address zero");
    ptest_assert_msg(Fread((short)fd, 2, NULL) == EIMBA, "Fread accepted a buffer at address zero");
#ifdef __x86_64__
    ptest_assert_msg(Rwabs(0, NULL, 1, 0, 2) == -1, "Rwabs accepted a buffer at address zero");
#endif
    ptest_assert_msg(Fread((short)fd, 2, &expected) == 2 && Fseek(0, (short)fd, 0) == 0 &&
                     Fread((short)fd, 2, (void *)MM_LOW_WORD) == 2 &&
                     mm_read_low_word() == expected,
                     "GEMDOS copyout did not use private low backing");
    Fclose((short)fd);

    fd = Fcreate(scratch, 0);
    ptest_assert_msg(fd >= 0, "could not create page-zero I/O fixture");
    if (fd < 0) return;
    ptest_assert_msg(Fwrite((short)fd, 2, NULL) == EIMBA && Fseek(0, (short)fd, 2) == 0,
                     "Fwrite accepted a buffer at address zero or changed the file");
    Fclose((short)fd);
    Fdelete(scratch);
}

static void test_page_zero(void)
{
    const long flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE;
    long result;

    ptest_assert_msg(!accessible(0, PAGE, 1), "page zero should start unmapped");
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0, PAGE, PROT_READ, flags & ~MAP_PRIVATE, -1, 0) == EINVAL,
                     "exact mapping accepted page zero without MAP_PRIVATE");
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0, PAGE, PROT_READ, flags | MAP_SHARED, -1, 0) == EINVAL,
                     "exact mapping accepted shared page zero");
    result = sys6(GEMDOS_MMAP, 0, 6 * PAGE, PROT_READ | PROT_WRITE, flags, -1, 0);
    ptest_assert_msg(result == 0, "fixed mapping did not map page zero exactly");
    if (result != 0) return;
    ptest_assert_msg(mm_read_low_word() == 0, "the process did not receive a zeroed low page");
    mm_write_low_word(0x1234);
    ptest_assert_msg(accessible(0, 6 * PAGE, 0), "Maccess rejected the private low range");
    ptest_assert_msg(sys6(GEMDOS_MMAP, 0, PAGE, PROT_READ, flags, -1, 0) == EACCDN &&
                     mm_read_low_word() == 0x1234, "exact mapping replaced private page zero");
    ptest_assert_msg(mprot(0, PAGE, PROT_READ) == 0 && accessible(0, PAGE, 1) &&
                     !accessible(0, PAGE, 0) && mm_read_low_word() == 0x1234,
                     "Mprot did not apply to page zero");
    ptest_assert_msg(mprot(0, PAGE, PROT_READ | PROT_WRITE) == 0, "could not restore write access");
    check_low_io(flags);
    ptest_assert_msg(munmap(0, 6 * PAGE) == 0 && !accessible(0, PAGE, 1),
                     "unmapping page zero did not restore the guard");
    result = sys6(GEMDOS_MMAP, 0, PAGE, PROT_READ, flags, -1, 0);
    ptest_assert_msg(result == 0, "could not remap page zero");
    if (result == 0) {
        ptest_assert_msg(mm_read_low_word() == 0, "remapped page zero retained stale data");
        ptest_assert_msg(munmap(0, PAGE) == 0, "could not release remapped page zero");
    }
}

static void test_file(void)
{
    long fd, m, rc, i;
    volatile unsigned char *p;
    static unsigned char page[2][PAGE];

    /* a file that is on every test disk, read with Fread() to compare with: the
     * test never writes to the disk */
    fd = Fopen(FIXTURE, 0);
    ptest_assert_msg(fd >= 0, "cannot open the fixture");
    if (fd < 0)
        return;
    Fseek(0L, (int)fd, 0);
    ptest_assert_msg(Fread((int)fd, 2 * PAGE, page) == 2 * PAGE, "cannot read the fixture");

    ptest_assert_msg(sys6(GEMDOS_MMAP,0,PAGE,PROT_READ,MAP_SHARED,fd,0) == EOPNOTSUPP,
                     "MAP_SHARED is refused by the disk file provider");
    m = sys6(GEMDOS_MMAP, 0L, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0L);
    ptest_assert_msg(m > 0, "Mmap(file) failed");
    if (m > 0)
    {
        p = (volatile unsigned char *)m;
        for (i = 0; i < 2 * PAGE; i++)
            if (p[i] != page[i / PAGE][i % PAGE])
            {
                ptest_fail("a file mapping does not show the file");
                break;
            }
#if defined(__mc68000__) && !defined(TEST_NO_RMW_FAULTS)
        /* a locked read-modify-write on a clean page is a write: the page is copied
         * (not on the 68030, where such a fault ends the process: the bus error
         * frame cannot be run again for it, as in FreeMiNT) */
        {
            volatile unsigned char *q = p + PAGE + 5;
            unsigned char before = page[1][5];

            __asm__ volatile ("tas %0" : "+m" (*q) : : "cc");
            ptest_assert_msg(*q == (unsigned char)(before | 0x80), "TAS on a clean file page is wrong");
        }
#endif
        /* writing to it makes the page private: the file stays as it is */
        p[10] = (unsigned char)(page[0][10] ^ 0xff);
        ptest_assert_msg(p[10] == (unsigned char)(page[0][10] ^ 0xff), "a private file page cannot be written");
        ptest_assert_msg(p[11] == page[0][11] && p[PAGE + 10] == page[1][10],
                         "the copy of a file page lost its neighbours");
        Fseek(10L, (int)fd, 0);
        {
            unsigned char byte;

            ptest_assert_msg(Fread((int)fd, 1L, &byte) == 1 && byte == page[0][10],
                             "a write to a private mapping reached the file");
        }
        ptest_assert_msg(munmap(m, 2 * PAGE) == 0, "Munmap(file) failed");
    }

    {
        static const long offsets[] = { 1, 28, PAGE - 1, PAGE };
        unsigned n;
        for (n = 0; n < sizeof(offsets) / sizeof(offsets[0]); n++) {
            long offset = offsets[n];
            m = sys6(GEMDOS_MMAP, 0L, PAGE, PROT_READ, MAP_PRIVATE, fd, offset);
            ptest_assert_msg(m > 0, "Mmap(file, byte offset) failed");
            if (m <= 0) continue;
            p = (volatile unsigned char *)m;
            for (i = 0; i < PAGE; i++)
                if (p[i] != page[(offset + i) / PAGE][(offset + i) % PAGE]) {
                    ptest_fail("file mapping lost its byte offset across a page boundary");
                    break;
                }
            ptest_assert_msg(munmap(m, PAGE) == 0, "Munmap(shifted file) failed");
        }
    }
    rc = sys6(GEMDOS_MMAP, 0L, PAGE, PROT_READ, MAP_PRIVATE, fd, 0x10000000L);
    ptest_assert_msg(rc == EIMBA, "Mmap(file, beyond its end) was not refused");
    rc = sys6(GEMDOS_MMAP, 0L, PAGE, PROT_READ, MAP_PRIVATE, 99L, 0L);
    ptest_assert_msg(rc < 0, "Mmap(bad handle) succeeded");

    Fclose((int)fd);
}

/* Keep the original open fid through unlink, replacement and the first fault. */
static void test_9p_backing(void)
{
    static const char name[] = "Q:\\MAP198.BIN";
    char byte = 0;
    long address, fd, replacement;
    volatile char *page;

    if (!(Drvmap() & (1L << 16)))
        return;
    fd = Fcreate(name, 0);
    ptest_assert_msg(fd >= 0, "create 9p mapping fixture");
    if (fd < 0) return;
    ptest_assert_msg(Fwrite((int)fd, 3, "old") == 3, "write original mapping bytes");
    Fclose((int)fd);
    fd = Fopen(name, 0);
    ptest_assert_msg(fd >= 0, "open original mapping");
    if (fd < 0) return;
    Fseek(1, (int)fd, 0);
    address = sys6(GEMDOS_MMAP, 0, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    ptest_assert_msg(address > 0, "admit 9p regular file for private mapping");
    if (address > 0) {
        page = (volatile char *)address;
        ptest_assert_msg(Fdelete(name) == 0, "unlink while mapped");
        replacement = Fcreate(name, 0);
        ptest_assert_msg(replacement >= 0, "replace mapped pathname");
        if (replacement >= 0)
            ptest_assert_msg(Fwrite((int)replacement, 3, "new") == 3, "write replacement");
        ptest_assert_msg(page[0] == 'o' && page[2] == 'd' && !page[3], "fault retained original and zero tail");
        ptest_assert_msg(Fread((int)fd, 1, &byte) == 1 && byte == 'l', "fault preserves shared cursor");
        Fclose((int)fd);
        page[0] = 'x';
        if (replacement >= 0) {
            Fseek(0, (int)replacement, 0);
            ptest_assert_msg(Fread((int)replacement, 1, &byte) == 1 && byte == 'n', "COW leaves replacement intact");
            Fclose((int)replacement);
        }
        ptest_assert_msg(munmap(address, PAGE) == 0, "release final mapping owner");
    } else {
        Fclose((int)fd);
    }
    Fdelete(name);
}

static void test_lazy_stack(void)
{
#if defined(__m68k__) && defined(TEST_IS_PRG)
    /* a classic PRG keeps its stack in its TPA and manages it itself (legacy_tpa) */
#else
    /* the stack grows as it is used: half a MiB, 16 KiB at a time (its limit is
     * this port's own Psetlimit() mode; the launcher may have set a lower one) */
    long limit = Psetlimit(0x100, -1L);

    if (limit < 0x100000L)
        ptest_assert_msg(Psetlimit(0x100, 0x100000L) >= 0, "cannot raise the stack limit");
    ptest_assert_msg(deep(31) != 0x7fffffffL, "the stack did not hold");
#endif
}

static void test_lazy_heap(void)
{
    volatile char *block;
    long i;

    /* Malloc() memory is there as it is touched */
    block = (volatile char *)Malloc(2L * 1024 * 1024);
    ptest_assert_msg(block != 0 && (long)block > 0, "Malloc(2 MiB) failed");
    if (block && (long)block > 0)
    {
        for (i = 0; i < 2L * 1024 * 1024; i += PAGE)
            block[i] = (char)(i >> 12);
        for (i = 0; i < 2L * 1024 * 1024; i += PAGE)
            if (block[i] != (char)(i >> 12))
            {
                ptest_fail("lazily backed Malloc() memory does not read back");
                break;
            }
        Mfree((void *)block);
    }
}

void test_mmap(void);

void test_mmap(void)
{
    long probe;

    ptest_begin("mmap");

    if (Ssystem(-1, 7, 0L) == EINVFN || !(Ssystem(7, 0L, 0L) & 1))
    {
#ifdef TEST_WITH_MMAP
        ptest_fail("the build has Mmap() but the processes have no address spaces");
#else
        ptest_pass();                   /* no address spaces of their own here */
#endif
        return;
    }
    probe = mmap_anon(0L, PAGE, PROT_READ);
    if (probe == EINVFN)
    {
#ifdef TEST_WITH_MMAP
        ptest_fail("Mmap() is built in but answers EINVFN");
#else
        ptest_pass();                   /* ... or no Mmap() */
#endif
        return;
    }
    ptest_assert_msg(probe > 0, "Mmap(one page) failed");
    if (probe > 0)
        munmap(probe, PAGE);

    test_anonymous();
    test_first_stores();
#if defined(__mc68000__) && !defined(TEST_NO_CROSSING)
    /* (not on the Falcon, under Hatari's 68030: a misaligned access across two lazy
     * pages sometimes ends in a bus error that the emulator delivers inside the next
     * interrupt, a panic of the kernel; to be checked with a newer WinUAE core, #737) */
    test_crossing_accesses();
#endif
    test_reservations();
    test_low_window();
    test_page_zero();
    test_file();
    test_9p_backing();
    test_lazy_stack();
    test_lazy_heap();
    ptest_pass();
}
