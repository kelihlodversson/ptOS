/*
 * tosvars.c - ordinary storage for the runtime TOS system variables
 *
 * Ssystem() translates historical selectors to these symbols. Flat TOS
 * builds still get fixed-address storage from tosvars.ld. Managed m68k
 * builds use this storage for runtime variables and keep the early-boot
 * state and crash record in a separate linker section.
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

#include "config.h"
#include "portab.h"
#include "biosdefs.h"
#include "cookie.h"
#include "tosvars.h"
#include "header.h"
#include "asm.h"

void (*etv_timer)(int);
LONG (*etv_critic)(WORD err, WORD dev);
void (*etv_term)(void);
void (*swv_vec)(void);

#if !ARCH_M68K
UBYTE *phystop;
WORD bootdev;
#endif
UBYTE *membot;
UBYTE *memtop;

volatile WORD flock;
WORD seekrate;
WORD timer_ms;
WORD fverify;
UBYTE defshiftmod;
UBYTE sshiftmod;

UBYTE *v_bas_ad;
volatile WORD vblsem;
WORD nvbls;
PFVOID *vblqueue;
const UWORD *colorptr;
volatile LONG frclock;

void (*hdv_init)(void);
LONG (*hdv_bpb)(WORD dev);
LONG (*hdv_rw)(WORD rw, UBYTE *buf, WORD cnt, WORD recnr, WORD dev, LONG lrecnr);
LONG (*hdv_boot)(void);
LONG (*hdv_mediach)(WORD dev);

WORD cmdload;
UBYTE conterm;
LONG savptr;
WORD nflops;
WORD save_row;
volatile LONG hz_200;
LONG drvbits;
UBYTE *dskbufp;
WORD dumpflg;

#if !ARCH_M68K
/*
 * unlike m68k, this isn't overlaid on any real ROM header memory -- neither
 * ARM nor x86-64 has software depending on the exact byte layout of
 * OSHEADER, so this is just an ordinary struct populated with the same
 * build-time values bios/arch/m68k/startup.S embeds in its own header.
 */
const OSHEADER os_header = {
    0,                                          /* os_entry (unused here) */
    0,                                          /* os_version */
    just_rts,                                   /* reseth */
    (OSHEADER *)&os_header,                     /* os_beg: ABI field is non-const */
    NULL,                                       /* os_end */
    NULL,                                       /* os_rsvl */
    NULL,                                       /* os_magic */
    OS_DATE,                                    /* os_date */
#if CONF_MULTILANG
    OS_CONF_MULTILANG,                          /* os_conf */
#else
    (OS_COUNTRY << 1) + OS_PAL,                 /* os_conf */
#endif
    OS_DOSDATE,                                 /* os_dosdate */
    NULL,                                       /* os_root */
    NULL,                                       /* os_kbshift */
    NULL,                                       /* os_run */
    0,                                          /* os_dummy */
};
#endif

const OSHEADER *sysbase;
UBYTE *end_os;
PRG_ENTRY *exec_os;
void (*dump_vec)(void);
void (*prt_stat)(void);
void (*prt_vec)(void);
void (*aux_stat)(void);
void (*aux_vec)(void);

struct cookie *p_cookies;

void (*bell_hook)(void);
void (*kcl_hook)(void);

LONG (*bconstat_vec[8])(void);
LONG (*bconin_vec[8])(void);
LONG (*bcostat_vec[8])(void);
LONG (*bconout_vec[8])(WORD, WORD);
/* PFVOID (a native function pointer, bios.c's own extern declaration),
 * not LONG (always 32-bit): on m68k/ARM the two are the same width, so a
 * LONG array here was silently ABI-compatible with every vbl_list[i]()
 * call site, but on x86-64 (LP64, 8-byte pointers) a LONG-sized element
 * is only half the storage each PFVOID slot needs, so vbl_list[4..7]
 * would read straight past this array's real end into whatever
 * followed it in memory -- and call that as code. */
PFVOID vbl_list[8];

/* on m68k this is patched externally in the OSXH header (see startup.S);
 * neither ARM nor x86-64 has such a header, so the boot delay is simply
 * always disabled. */
#if !ARCH_M68K
UBYTE osxhbootdelay;
#endif
