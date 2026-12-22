#!/bin/sh
# Run production timer preemption with the native ROM fixtures.
# Usage: tools/ci-hatari-preemption.sh [CPU [ABI-FPU]]
# HATARI_TIMER_SUITE selects the focused PR shell or the full regression shell.
set -eu
mkdir -p logs
cpu=${1:-68040}
case $cpu in
    68030) config=falcon-aspace; falcon=f030a; tt=tta ;;
    68040) config=falcon-aspace040; falcon=f040a; tt=tt040a ;;
    *) echo "unsupported Hatari timer CPU: $cpu" >&2; exit 2 ;;
esac
suite=${HATARI_TIMER_SUITE:-full}
case $suite in
    focused) disk=test-hd-hatari-timer.img ;;
    full) disk=test-hd-shell.img ;;
    *) echo "unsupported Hatari timer suite: $suite" >&2; exit 2 ;;
esac

profile=${2:-}
log_prefix=logs/hatari-preemption
if [ -n "$profile" ]; then
    case "$cpu:$profile" in
        68030:stack-none|68030:stack-68881|68030:stack-68882|68030:fastcall-68882|\
        68040:stack-internal|68040:fastcall-internal) ;;
        *) echo "unsupported Hatari timer profile: $cpu/$profile" >&2; exit 2 ;;
    esac
    HATARI_TIMER_FASTCALL=0
    [ "${profile%%-*}" != fastcall ] || HATARI_TIMER_FASTCALL=1
    HATARI_TIMER_FPU=${profile#*-}
    [ "$cpu" != 68040 ] || HATARI_TIMER_FPU=
    export HATARI_TIMER_FASTCALL HATARI_TIMER_FPU
    log_prefix=$log_prefix-$cpu-$profile

    # Make reads dependency files even for distclean. Remove any partial
    # files left behind by a timed-out profile before it parses them.
    git clean -qfdx -- obj/
    make distclean >/dev/null
fi

rom=ptos1024k.img
if [ "$cpu" = 68040 ] && [ "${HATARI_TIMER_FASTCALL:-0}" = 1 ]; then
    rom=ptos512k.img
fi
make "${config}_defconfig"
CONFIG_= python3 - <<'PYCONFIG'
import kconfiglib, os
k = kconfiglib.Kconfig()
k.load_config()
fastcall = os.environ.get('HATARI_TIMER_FASTCALL') == '1'
# The full test kernel includes ext2 and the native test transports.
if not (k.syms['CONF_M68K_ROM_WINDOW_040'].str_value == 'y' and fastcall):
    k.syms['TARGET_1024'].set_value(2)
    assert k.syms['TARGET_1024'].str_value == 'y'
for name in ('OPTIMIZE_SIZE', 'CONF_WITH_EXIT_HANDOFF_TEST',
             'CONF_WITH_PRIVATE_CLONE_TEST', 'CONF_WITH_PROCESS_FILES_TEST'):
    k.syms[name].set_value(2)
    assert k.syms[name].str_value == 'y', name
if fastcall:
    k.syms['CONF_WITH_MFASTCALL'].set_value(2)
    assert any(k.syms[name].str_value == 'y' for name in
               ('CONF_M68K_PREEMPT_030', 'CONF_M68K_PREEMPT_040_FASTCALL'))
if ((k.syms['CONF_M68K_PREEMPT_030'].str_value == 'y' and
     os.environ.get('HATARI_TIMER_FPU', '68882') == '68882') or
        k.syms['CONF_M68K_PREEMPT_040_FASTCALL'].str_value == 'y'):
    for name in ('CONF_WITH_USER_CALLBACKS', 'CONF_WITH_CALLBACK_FPU_TEST'):
        k.syms[name].set_value(2)
        assert k.syms[name].str_value == 'y', name
assert k.syms['CONF_WITH_FORK'].str_value == 'n'
k.syms['CONF_WITH_FORK_RETURN_TEST'].set_value(0)
assert k.syms['CONF_WITH_SAVED_RETURN'].str_value == ('n' if fastcall else 'y')
assert k.syms['CONF_WITH_MFASTCALL'].str_value == ('y' if fastcall else 'n')
assert k.syms['CONF_WITH_IRQ_RESTART_TEST'].str_value == 'n'
k.write_config()
PYCONFIG
cp "${KCONFIG_CONFIG:-.config}" "$log_prefix.config"
make -j"$(getconf _NPROCESSORS_ONLN)" >"$log_prefix.build" 2>&1 || {
    tail -35 "$log_prefix.build"
    exit 1
}
cp obj/auto.conf "$log_prefix.auto.conf"
make "$disk" >"$log_prefix.testdisk" 2>&1
callback_check=
if grep -qx 'CONF_WITH_CALLBACK_FPU_TEST=y' "${KCONFIG_CONFIG:-.config}"; then
    callback_check=--require-callback-fpu
fi
halt=$(awk '/^ +0x[0-9a-f]+ +halt$/ { print $1; exit }' emutos.map)
panic=$(awk '/^ +0x[0-9a-f]+ +dopanic$/ { print $1; exit }' emutos.map)
test -n "$halt"
test -n "$panic"
run_mode() {
    python3 tools/run-hatari-tests.py --tos "$rom" --disk "$disk" \
        --mode "$1" ${HATARI_TIMER_FPU:+--timer-fpu "$HATARI_TIMER_FPU"} \
        --timer-suite "$suite" ${callback_check:+"$callback_check"} \
        --timeout 1200 --require-native-preemption --halt "$halt" --panic "$panic" \
        >"$log_prefix-$1.log" 2>&1
}

report_mode() {
    mode=$1
    if wait "$2"; then
        echo "$mode:"
        grep -E 'native timer|Summary' "$log_prefix-$mode.log"
    else
        echo "::error title=$mode::Hatari timer regression failed in $mode"
        tail -45 "$log_prefix-$mode.log"
        return 1
    fi
}

# The runner copies the disk for each emulator. Both can read the same ROM.
run_mode "$falcon" &
falcon_pid=$!
run_mode "$tt" &
tt_pid=$!
status=0
report_mode "$falcon" "$falcon_pid" || status=1
report_mode "$tt" "$tt_pid" || status=1
exit "$status"
