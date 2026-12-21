/* Fixture-only CPU/IRQ endpoints. Tests including the actual scheduler supply
 * stronger definitions backed by its real CPU record and hosted IRQ model. */
#include <stdlib.h>
#include "emutos.h"
#include "gemerror.h"
#include "string.h"
#include "kowner.h"
#include "ksched.h"
#include "../bdos/kthread.h"
#include "../bdos/kproc.h"
#include "../bdos/kthread_context.h"
void __attribute__((weak, noreturn)) panic(const char *format, ...)
{ (void)format; abort(); }
/* These fixtures have one executing owner unless they provide a scheduler model. */
UQUAD __attribute__((weak)) ksched_context_id(void) { return 1; }
void __attribute__((weak)) kthread_forget_completions(struct kproc *process)
{ (void)process; }
BOOL __attribute__((weak)) kproc_group_status(const KPROC *process, UWORD *status)
{ (void)process; (void)status; return FALSE; }
static KOWNER_CPU cpu;
static uintptr_t flags=0x200;
KOWNER_CPU *__attribute__((weak)) kowner_cpu(void) { return &cpu; }
uintptr_t __attribute__((weak)) kowner_irq_save(void)
{ uintptr_t saved=flags;flags=0;return saved; }
void __attribute__((weak)) kowner_irq_restore(uintptr_t saved) { flags=saved; }

/* These minimal MMU models have no retired IRQ pins. Fixtures exercising
 * retired mappings supply their own backend query. */
BOOL __attribute__((weak)) aspace_retired_pin_overlap(const ASPACE *as,VADDR va,VADDR bytes)
{ (void)as; (void)va; (void)bytes; return FALSE; }
BOOL __attribute__((weak)) aspace_retired_pin_next(const ASPACE *as,VADDR from,VADDR *va,VADDR *bytes)
{ (void)as; (void)from; (void)va; (void)bytes; return FALSE; }


/* Model allocation/publication of an IRQ owner for scheduler fixtures that
 * exercise the launcher without a hardware return frame. */
LONG __attribute__((weak)) interrupt_restart_reserve(IRQ_RESTART *restart)
{
    if (restart->state!=IRQ_RESTART_EMPTY)
        abort();
#if CONF_WITH_IRQ_RESTART_TEST
    restart->automatic=TRUE;
#endif
    restart->state=IRQ_RESTART_ARMED;
    return E_OK;
}
void __attribute__((weak)) interrupt_restart_dispose(KTHREAD_CONTEXT *context)
{
    if (context->irq_restart.code || context->irq_restart.stack)
        abort();
    memset(&context->irq_restart,0,sizeof(context->irq_restart));
}
void __attribute__((weak)) interrupt_restart_root_ack(KTHREAD_CONTEXT *context)
{
    if (context->irq_restart.state==IRQ_RESTART_FROZEN)
        abort(); /* This fixture has no hardware continuation to acknowledge. */
}
void __attribute__((weak)) interrupt_restart_reap(KTHREAD_CONTEXT *context)
{
    if (context->irq_restart.reap_pending)
        abort(); /* No IRQ lease could have been activated. */
}
