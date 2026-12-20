#!/bin/sh
# Run production timer preemption with the full native ROM fixtures.
set -eu
mkdir -p logs
cpu=${1:-68040}
case $cpu in
    68030) config=falcon-aspace; modes="f030a tta" ;;
    68040) config=falcon-aspace040; modes="f040a tt040a" ;;
    *) echo "unsupported Hatari timer CPU: $cpu" >&2; exit 2 ;;
esac
make "${config}_defconfig"
CONFIG_= python3 - <<'PYCONFIG'
import kconfiglib, os
k = kconfiglib.Kconfig()
k.load_config()
# The complete native test kernel exceeds the 512-KB image at -O2. Use the
# existing size profile; retain the selected ABI, MMU/FPU and every probe.
k.syms['OPTIMIZE_SIZE'].set_value(2)
assert k.syms['OPTIMIZE_SIZE'].str_value == 'y'
for name in ('CONF_WITH_EXIT_HANDOFF_TEST',
             'CONF_WITH_PRIVATE_CLONE_TEST', 'CONF_WITH_PROCESS_FILES_TEST'):
    k.syms[name].set_value(2)
    assert k.syms[name].str_value == 'y', name
fastcall = os.environ.get('HATARI_TIMER_FASTCALL') == '1'
if fastcall:
    assert k.syms['CONF_M68K_PREEMPT_030'].str_value == 'y'
    k.syms['CONF_WITH_MFASTCALL'].set_value(2)
if (k.syms['CONF_M68K_PREEMPT_030'].str_value == 'y' and
        os.environ.get('HATARI_TIMER_FPU', '68882') == '68882'):
    for name in ('CONF_WITH_USER_CALLBACKS', 'CONF_WITH_CALLBACK_FPU_TEST'):
        k.syms[name].set_value(2)
        assert k.syms[name].str_value == 'y', name
assert k.syms['CONF_WITH_PREEMPTION'].str_value == 'y'
assert k.syms['CONF_WITH_FORK'].str_value == 'n'
k.syms['CONF_WITH_FORK_RETURN_TEST'].set_value(0)
assert k.syms['CONF_WITH_SAVED_RETURN'].str_value == ('n' if fastcall else 'y')
assert k.syms['CONF_WITH_MFASTCALL'].str_value == ('y' if fastcall else 'n')
assert k.syms['CONF_WITH_IRQ_RESTART_TEST'].str_value == 'n'
k.write_config()
PYCONFIG
make -j"$(getconf _NPROCESSORS_ONLN)" >logs/hatari-preemption.build 2>&1 || {
    tail -35 logs/hatari-preemption.build
    exit 1
}
make test-hd-shell >logs/hatari-preemption.testdisk 2>&1
halt=$(awk '/^ +0x[0-9a-f]+ +halt$/ { print $1; exit }' emutos.map)
panic=$(awk '/^ +0x[0-9a-f]+ +dopanic$/ { print $1; exit }' emutos.map)
test -n "$halt"
test -n "$panic"
for mode in $modes; do
    halt_args=
    case $mode in
        tta|tt040a) halt_args="--halt $halt --panic $panic" ;;
    esac
    python3 tools/run-hatari-tests.py --tos ptos512k.img --disk test-hd-shell.img \
        --mode "$mode" ${HATARI_TIMER_FPU:+--timer-fpu "$HATARI_TIMER_FPU"} \
        --timeout 1200 --require-native-preemption $halt_args \
        >"logs/hatari-preemption-$mode.log" 2>&1 || {
        tail -45 "logs/hatari-preemption-$mode.log"
        exit 1
    }
    grep -E 'native timer|Summary' "logs/hatari-preemption-$mode.log"
done
