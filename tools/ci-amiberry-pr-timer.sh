#!/bin/sh
# Run one representative production timer profile on the given Amiga CPU.
set -eu

cpu=${1:-}
case $cpu in
    68030)
        config=amiga-aspace
        AMIBERRY_FPU=68882
        TIMER_STACK_ABI=1
        ;;
    68040|68060)
        config=amiga-aspace040
        AMIBERRY_FPU=$cpu
        TIMER_STACK_ABI=0
        ;;
    *)
        echo "Usage: $0 68030|68040|68060" >&2
        exit 2
        ;;
esac
export AMIBERRY_FPU TIMER_STACK_ABI
export NATIVE_THREADS=1 REQUIRE_FPIAR=1 IRQ_COPY_PROOF=1 NATIVE_PREEMPT=1 AMIBERRY_SOFTFLOAT=1

# Make parses dependency files even for distclean.
git clean -qfdx -- obj/
make distclean >/dev/null
exec sh tools/ci-amiberry.sh "$config:$cpu"
