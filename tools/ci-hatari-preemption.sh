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
    python3 tools/run-hatari-tests.py --tos "$rom" --disk test-hd-shell.img \
        --mode "$mode" ${HATARI_TIMER_FPU:+--timer-fpu "$HATARI_TIMER_FPU"} \
        --timeout 1200 --require-native-preemption --halt "$halt" --panic "$panic" \
        >"logs/hatari-preemption-$mode.log" 2>&1 || {
        tail -45 "logs/hatari-preemption-$mode.log"
        exit 1
    }
    grep -E 'native timer|Summary' "logs/hatari-preemption-$mode.log"
done
