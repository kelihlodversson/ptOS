/*
 * irq.c - x86-64 device-IRQ setup and dispatch for pc-x86_64 (#335)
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
#include "idt.h"
#include "pic.h"
#include "pit.h"
#include "ps2.h"
#include "machine.h"
#include "io.h"
#include "vectors.h"
#include "earlycon.h"
#include "ikbd.h"
#if CONF_WITH_PCI_PC
#include "kowner.h"
#include "pc_pci_irq.h"
#endif
#if CONF_WITH_CUIS && CONF_WITH_X86_64_MEMTEST
#include "pc_x86_64_memtest.h"
#endif

/* The 200 Hz rate every other pTOS machine's own hardware timer drives
 * vector_5ms()/int_timerc() at (see bios/arch/x86_64/vectors.c's own
 * comment) -- not this file's own invention. */
#define SYSTEM_TICK_HZ 200

/* irqasm.S's own entry stubs, numbered by IDT vector. */
extern void x86_64_irq32(void);
extern void x86_64_irq33(void);
extern void x86_64_irq36(void);
extern void x86_64_irq44(void);

#if CONF_WITH_PCI_PC
extern void x86_64_irq37(void);
extern void x86_64_irq41(void);
extern void x86_64_irq42(void);
extern void x86_64_irq43(void);

#define PC_PCI_IRQ_HOOKS 8
#define PC_ELCR_BASE 0x4d0

struct pc_pci_irq_hook {
    PCI_HANDLE handle;
    pci_interrupt_handler_t callback;
    void *param;
    UBYTE line;
};

static struct pc_pci_irq_hook pci_hooks[PC_PCI_IRQ_HOOKS];
static BOOL pci_irq_live;

static BOOL pc_pci_irq_line(unsigned line)
{
    return line == 5 || line == 9 || line == 10 || line == 11;
}

static void pc_pci_irq_enable(unsigned line)
{
    UWORD port = PC_ELCR_BASE + line / 8;

    port_outb(port, port_inb(port) | (1U << (line % 8)));
    x86_64_pic_unmask(line);
}

LONG pc_pci_irq_register(PCI_HANDLE handle, UBYTE line, pci_interrupt_handler_t handler, void *param)
{
    struct pc_pci_irq_hook *empty = NULL;
    uintptr_t flags;
    unsigned i;
    LONG result = PCI_GENERAL_ERROR;

    if (!pc_pci_irq_line(line))
        return PCI_FUNC_NOT_SUPPORTED;

    flags = kowner_irq_save();
    for (i = 0; i < PC_PCI_IRQ_HOOKS; i++) {
        struct pc_pci_irq_hook *hook = &pci_hooks[i];

        if (hook->handle == handle)
            goto done;
        if (!hook->handle && !empty)
            empty = hook;
    }
    if (empty) {
        empty->handle = handle;
        empty->line = line;
        empty->callback = handler;
        empty->param = param;
        if (pci_irq_live)
            pc_pci_irq_enable(line);
        result = PCI_SUCCESSFUL;
    }
done:
    kowner_irq_restore(flags);
    return result;
}

LONG pc_pci_irq_unregister(PCI_HANDLE handle)
{
    uintptr_t flags = kowner_irq_save();
    unsigned i, line = 0;

    for (i = 0; i < PC_PCI_IRQ_HOOKS; i++) {
        if (pci_hooks[i].handle == handle) {
            line = pci_hooks[i].line;
            pci_hooks[i].handle = PCI_HANDLE_NONE;
            break;
        }
    }
    if (line && pci_irq_live) {
        for (i = 0; i < PC_PCI_IRQ_HOOKS; i++)
            if (pci_hooks[i].handle && pci_hooks[i].line == line)
                break;
        if (i == PC_PCI_IRQ_HOOKS)
            x86_64_pic_mask(line);
    }
    kowner_irq_restore(flags);
    return line ? PCI_SUCCESSFUL : PCI_BAD_HANDLE;
}

static void pc_pci_irq_dispatch(unsigned line)
{
    unsigned i;

    for (i = 0; i < PC_PCI_IRQ_HOOKS; i++) {
        const struct pc_pci_irq_hook *hook = &pci_hooks[i];

        if (hook->handle && hook->line == line)
            hook->callback(hook->param);
    }
}

static void pc_pci_irq_init(void)
{
    unsigned i;

    x86_64_idt_set_gate(37, x86_64_irq37);
    x86_64_idt_set_gate(41, x86_64_irq41);
    x86_64_idt_set_gate(42, x86_64_irq42);
    x86_64_idt_set_gate(43, x86_64_irq43);
    pci_irq_live = TRUE;
    for (i = 0; i < PC_PCI_IRQ_HOOKS; i++)
        if (pci_hooks[i].handle)
            pc_pci_irq_enable(pci_hooks[i].line);
}
#endif

/* Called from irqasm.S's common trampoline for every device IRQ this
 * machine handles. Always sends EOI, even for a vector with no case
 * below (unreachable in practice: the PIC is never unmasked for a line
 * without a case here -- see machine_irq_init()), so a stray/spurious IRQ
 * can never leave a chip believing itself still "in service" and unable
 * to raise another. */
void x86_64_pc_irq_dispatch(int vector);
void x86_64_pc_irq_dispatch(int vector)
{
    switch (vector) {
    case X86_64_PIC1_VECTOR_BASE + X86_64_IRQ_TIMER:
        vector_5ms();
#if CONF_WITH_CUIS && CONF_WITH_X86_64_MEMTEST
        x86_64_memtest_cuis_tick();
#endif
        break;
    case X86_64_PIC1_VECTOR_BASE + X86_64_IRQ_KEYBOARD:
        x86_64_ps2_keyboard_irq();
        break;
    case X86_64_PIC1_VECTOR_BASE + X86_64_IRQ_COM1:
#if CONF_SERIAL_CONSOLE && !CONF_SERIAL_CONSOLE_POLLING_MODE
        while (earlycon_can_read())
            push_ascii_ikbdiorec(earlycon_read_byte());
#endif
        break;
    case X86_64_PIC2_VECTOR_BASE + (X86_64_IRQ_MOUSE - 8):
        x86_64_ps2_mouse_irq();
        break;
#if CONF_WITH_PCI_PC
    default:
        pc_pci_irq_dispatch(vector - X86_64_PIC1_VECTOR_BASE);
        break;
#endif
    }

    x86_64_pic_send_eoi(vector);
}

/*
 * Remaps and configures the legacy PIC (bios/machine/pc-x86_64/pic.h),
 * installs this machine's three device-IRQ IDT gates (timer, keyboard,
 * mouse -- irqasm.S's own stubs), programs the PIT for a 200 Hz tick
 * (pit.h) and brings up the PS/2 controller (ps2.h), unmasks all
 * three lines, and finally enables interrupts (`sti`).  Declared in
 * bios/machine.h and called by
 * bios/bios.c once every other machine's platform-specific setup has already
 * run, so the very first interrupt that can arrive always has a real,
 * installed handler waiting for it.  Must run after x86_64_idt_init()
 * (bios/arch/x86_64/idt.c) and x86_64_gdt_init() (the IDT and its gates must
 * exist before this adds more of them).
 */
void machine_irq_init(void)
{
    x86_64_pic_remap();
#if CONF_WITH_PCI_PC
    pc_pci_irq_init();
#endif

    x86_64_idt_set_gate(X86_64_PIC1_VECTOR_BASE + X86_64_IRQ_TIMER, x86_64_irq32);
    x86_64_idt_set_gate(X86_64_PIC1_VECTOR_BASE + X86_64_IRQ_KEYBOARD, x86_64_irq33);
    x86_64_idt_set_gate(X86_64_PIC1_VECTOR_BASE + X86_64_IRQ_COM1, x86_64_irq36);
    x86_64_idt_set_gate(X86_64_PIC2_VECTOR_BASE + (X86_64_IRQ_MOUSE - 8), x86_64_irq44);

    x86_64_pit_init(SYSTEM_TICK_HZ);
    x86_64_ps2_init();

    x86_64_pic_unmask(X86_64_IRQ_TIMER);
    x86_64_pic_unmask(X86_64_IRQ_KEYBOARD);
    x86_64_pic_unmask(X86_64_IRQ_MOUSE);
#if CONF_SERIAL_CONSOLE && !CONF_SERIAL_CONSOLE_POLLING_MODE
    x86_64_pic_unmask(X86_64_IRQ_COM1);
    earlycon_enable_rx_interrupt();
#endif

    x86_64_sti();
}
