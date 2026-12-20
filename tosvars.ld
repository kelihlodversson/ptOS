/*
 * tosvars.ld - TOS system variables
 *
 * Copyright (C) 2005-2022 The EmuTOS development team
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

/*
 * The TOS system variables have been officially documented by Atari.
 * The classic offsets in 0x380-0x800 still describe the flat TOS layout.
 * In managed m68k builds this section is in the supervisor window, and
 * runtime fields marked TOSVAR_RUNTIME are ordinary objects in tosvars.c.
 * Documentation: https://freemint.github.io/tos.hyp/en/bios_sysvars.html
 */

/*
 * Note: this linker script fragment is included from emutos.ld.
 * It is preprocessed, to allow #include, #define, #if, etc.
 */

 /* ==== Start of Exception related variables ================================ */
#define TOSVAR(name, address) C_SYM(name) = address
#if ARCH_M68K && CONF_WITH_PROCESS_ASPACES
#define TOSVAR_RUNTIME(name, address)
#else
#define TOSVAR_RUNTIME(name, address) TOSVAR(name, address)
#endif
#if !NO_LOW_MEMORY
/* A higher-half kernel has nothing at these addresses: there the crash page
 * is made of ordinary variables (bios/arch/arm/vectors.c) */
TOSVAR(proc_lives, 0x380);      /* validates system crash page, if 0x12345678 */
TOSVAR(proc_dregs, 0x384);      /* saved registers d0-d7 */
TOSVAR(proc_aregs, 0x3a4);      /* saved registers a0-a7 */
TOSVAR(proc_enum, 0x3c4);       /* vector number of crash exception */
TOSVAR(proc_usp, 0x3c8);        /* saved user stackpointer */
TOSVAR(proc_stk, 0x3cc);        /* 16 words from exception stack */
#else
/* proc_dregs holds all 16 registers panic() saves in one block, the address
 * registers after the data registers as at 0x384 */
TOSVAR(proc_aregs, C_SYM(proc_dregs) + 32);
#endif

/* ==== Start of System variables =========================================== */
#if !NO_LOW_MEMORY
C_SYM(sysvars_start) = 0x400;
#endif
/*
 * These slots are used only by m68k. Standalone symbols in this section
 * would override matching C definitions, so managed m68k must omit each
 * runtime symbol that is provided by tosvars.c.
 */
#if ARCH_M68K
TOSVAR_RUNTIME(etv_timer, 0x400);        /* GEM event timer vector */
TOSVAR_RUNTIME(etv_critic, 0x404);       /* GEM critical error handler */
TOSVAR_RUNTIME(etv_term, 0x408);         /* GEM program termination vector */
TOSVAR(etv_xtra, 0x40c);         /* GEM additional vectors (unused) */
TOSVAR(memvalid, 0x420);         /* memory conf valid, if 0x752019f3 */
TOSVAR(memctrl, 0x424);          /* copy of contents of 0xffff8001 */
TOSVAR(resvalid, 0x426);         /* validates resvector, if 0x31415926 */
TOSVAR(resvector, 0x42a);        /* reset vector */
TOSVAR(phystop, 0x42e);          /* physical top of RAM */
TOSVAR_RUNTIME(membot, 0x432);           /* start of TPA (user memory) */
TOSVAR_RUNTIME(memtop, 0x436);           /* end of TPA (user memory) */
TOSVAR(memval2, 0x43a);          /* validates memcntrl/memconf, if 0x237698aa */
TOSVAR_RUNTIME(flock, 0x43e);            /* if != 0, VBL floppy routine is disabled */
TOSVAR_RUNTIME(seekrate, 0x440);         /* floppy seek rate */
TOSVAR_RUNTIME(timer_ms, 0x442);         /* time between timer calls in ms */
TOSVAR_RUNTIME(fverify, 0x444);          /* if != 0, verify floppy writes */
TOSVAR(bootdev, 0x446);          /* default boot drive */
TOSVAR(palmode, 0x448);          /* 0 = NTSC, else PAL */
TOSVAR_RUNTIME(defshiftmod, 0x44a);      /* default video resolution */
TOSVAR_RUNTIME(sshiftmod, 0x44c);        /* copy of contents of 0xffff8260 */
TOSVAR_RUNTIME(v_bas_ad, 0x44e);         /* screen base address */
TOSVAR_RUNTIME(vblsem, 0x452);           /* if > 0, the VBL routine is executed */
TOSVAR_RUNTIME(nvbls, 0x454);            /* number of VBL routines */
TOSVAR_RUNTIME(vblqueue, 0x456);         /* pointer to list of VBL routines */
TOSVAR_RUNTIME(colorptr, 0x45a);         /* pointer to color palette to be loaded */
TOSVAR(screenpt, 0x45e);         /* pointer to video RAM for next VBL */
TOSVAR(vbclock, 0x462);          /* number of VBL routines executed */
TOSVAR_RUNTIME(frclock, 0x466);          /* number of VBL routines processed */
TOSVAR_RUNTIME(hdv_init, 0x46a);         /* vector for hard disk initialization */
TOSVAR_RUNTIME(swv_vec, 0x46e);          /* vector for resolution change */
TOSVAR_RUNTIME(hdv_bpb, 0x472);          /* vector for getbpb for harddisk */
TOSVAR_RUNTIME(hdv_rw, 0x476);           /* vector for read/write for harddisk */
TOSVAR_RUNTIME(hdv_boot, 0x47a);         /* vector for hard disk boot */
TOSVAR_RUNTIME(hdv_mediach, 0x47e);      /* vector for hard disk media change */
TOSVAR_RUNTIME(cmdload, 0x482);          /* if not 0, load command.prg after boot */
TOSVAR_RUNTIME(conterm, 0x484);          /* attribute vector for console output */
TOSVAR(trp14ret, 0x486);         /* return address for trap #14 (unused) */
TOSVAR(criticret, 0x48a);        /* return address for critical error hndlr */
TOSVAR(themd, 0x48e);            /* first memory descriptor block */
____md          = 0x49e;         /* private space for additional memory descriptors */
TOSVAR_RUNTIME(savptr, 0x4a2);           /* pointer to BIOS save register block */
TOSVAR_RUNTIME(nflops, 0x4a6);           /* number of connected floppy drives */
TOSVAR(con_state, 0x4a8);        /* vector for screen output */
TOSVAR_RUNTIME(save_row, 0x4ac);         /* temporary storage for cursor line pos. */
TOSVAR(sav_context, 0x4ae);      /* ptr to save area for exception processing */
TOSVAR(bufl, 0x4b2);             /* pointers to buffer ctrl blocks for GEMDOS */
TOSVAR_RUNTIME(hz_200, 0x4ba);           /* counter for 200 Hz system clock */
TOSVAR(the_env, 0x4be);          /* pointer to default environment string */
TOSVAR_RUNTIME(drvbits, 0x4c2);          /* bit allocation for physical drives */
TOSVAR_RUNTIME(dskbufp, 0x4c6);          /* pointer to disk buffer */
TOSVAR(autopath, 0x4ca);         /* pointer to auto-execute path */
TOSVAR_RUNTIME(vbl_list, 0x4ce);         /* pointers to 8 VBL routines */
TOSVAR_RUNTIME(dumpflg, 0x4ee);          /* flag for screen dump */
TOSVAR(prtabt, 0x4f0);           /* printer abort flag */
TOSVAR_RUNTIME(sysbase, 0x4f2);          /* pointer to start of OS */
TOSVAR(shell_p, 0x4f6);          /* pointer to shell */
TOSVAR_RUNTIME(end_os, 0x4fa);           /* pointer to end of OS */
TOSVAR_RUNTIME(exec_os, 0x4fe);          /* pointer to entry point of OS */
TOSVAR_RUNTIME(dump_vec, 0x502);         /* pointer to screen dump routine */
TOSVAR_RUNTIME(prt_stat, 0x506);         /* pointer to prv_lsto */
TOSVAR_RUNTIME(prt_vec, 0x50a);          /* pointer to prv_lst */
TOSVAR_RUNTIME(aux_stat, 0x50e);         /* pointer to prv_auxo */
TOSVAR_RUNTIME(aux_vec, 0x512);          /* pointer to prv_aux */
TOSVAR(pun_ptr, 0x516);          /* if AHDI, pointer to pun_info */
TOSVAR(memval3, 0x51a);          /* memory conf valid if = $5555aaaa */
TOSVAR_RUNTIME(bconstat_vec, 0x51e);     /* 8 pointers to input-status routines */
TOSVAR_RUNTIME(bconin_vec, 0x53e);       /* 8 pointers to input routines */
TOSVAR_RUNTIME(bcostat_vec, 0x55e);      /* 8 pointers to output-status routines */
TOSVAR_RUNTIME(bconout_vec, 0x57e);      /* 8 pointers to output routines */
TOSVAR(longframe, 0x59e);        /* if not 0, then not 68000 - use long stack frames */
TOSVAR_RUNTIME(p_cookies, 0x5a0);        /* pointer to cookie jar */
TOSVAR(ramtop, 0x5a4);           /* top of TT-RAM, or NULL if no TT-RAM is present */
TOSVAR(ramvalid, 0x5a8);         /* if equal to RAMVALID_MAGIC, then ramtop is valid */
TOSVAR_RUNTIME(bell_hook, 0x5ac);        /* pointer to routine for system bell */
TOSVAR_RUNTIME(kcl_hook, 0x5b0);         /* pointer to routine for system keyclick */
/*
 * We can add any undocumented variables here, they will have fixed addresses
 * and will be accessible in supervisor mode only.
 */

#if CONF_DETECT_FIRST_BOOT_WITHOUT_MEMCONF
                                /* any location not cleared on reset is ok */
TOSVAR(warm_magic, 0x6fc);       /* set to WARM_MAGIC if next boot must not */
                                /* be considered as a first boot (reset) */
#endif

#endif /* ARCH_M68K */

/*
 * The sysvars region ends at 0x800.
 */
