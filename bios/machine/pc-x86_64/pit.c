/*
 * pit.c - x86-64 legacy 8253/8254 PIT (programmable interval timer)
 *
 * Copyright (C) 2025-2026 The pTOS development team.
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

#include "config.h"
#ifndef MACHINE_PC_X86_64
#error This file must only be compiled for the pc-x86_64 machine
#endif

#include "portab.h"
#include "io.h"
#include "kowner.h"
#include "pit.h"

#define PIT_CHANNEL0_DATA 0x40
#define PIT_COMMAND       0x43

/* Channel 0, mode 2 (rate generator), lobyte/hibyte access, binary
 * (not BCD) counting -- the standard "periodic IRQ0 tick" setup every
 * PC BIOS/OS has used since the original IBM PC. */
#define PIT_CMD_CHANNEL0_MODE2_LOHI 0x34

/* The PIT's own fixed input clock (Intel 8254 datasheet, and the
 * documented frequency of the IBM PC/AT's crystal-derived clock every
 * PC-compatible chipset, real or emulated, still honours): 1.193182 MHz.
 * Truncated to a whole number for the reload-value division below --
 * the resulting ~0.0026% rate error is far smaller than this tick's own
 * consumers (key repeat timing, VBL emulation) need to be exact to. */
#define PIT_INPUT_HZ 1193182UL
#define PIT_CHANNEL2_DATA 0x42
#define PIT_CHANNEL2_MODE0_LOHI 0xb0
#define PIT_PORT_B 0x61
#define PIT2_GATE 0x01
#define PIT2_SPEAKER 0x02
#define PIT2_OUTPUT 0x20

void x86_64_pit_init(UWORD hz)
{
    ULONG divisor = PIT_INPUT_HZ / hz;

    port_outb(PIT_COMMAND, PIT_CMD_CHANNEL0_MODE2_LOHI);
    port_outb(PIT_CHANNEL0_DATA, (UBYTE)(divisor & 0xFF));
    port_outb(PIT_CHANNEL0_DATA, (UBYTE)((divisor >> 8) & 0xFF));
}

/* Channel 2 can be polled even before the IRQ0 clock is enabled. */
void x86_64_pit_delay_us(ULONG us)
{
    while (us) {
        ULONG chunk = us > 10000UL ? 10000UL : us;
        ULONG ticks = (chunk * 1194UL + 999UL) / 1000UL;
        ULONG polls = 200000UL;
        uintptr_t flags = kowner_irq_save();
        UBYTE port_b = port_inb(PIT_PORT_B);
        UBYTE quiet = port_b & ~(PIT2_GATE | PIT2_SPEAKER);

        port_outb(PIT_PORT_B, quiet);
        port_outb(PIT_COMMAND, PIT_CHANNEL2_MODE0_LOHI);
        port_outb(PIT_CHANNEL2_DATA, (UBYTE)ticks);
        port_outb(PIT_CHANNEL2_DATA, (UBYTE)(ticks >> 8));
        port_outb(PIT_PORT_B, quiet | PIT2_GATE);
        while (!(port_inb(PIT_PORT_B) & PIT2_OUTPUT) && --polls)
            ;
        port_outb(PIT_PORT_B, port_b);
        kowner_irq_restore(flags);
        if (!polls)
            return;
        us -= chunk;
    }
}
