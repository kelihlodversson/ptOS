#!/bin/bash
# Build and run one native graphics profile on its existing QEMU runner.
# Usage: tools/ci-native-graphics.sh arm|m68k desktop|cdis|cdis-fastcall
set -euo pipefail

arch=${1:?expected arm or m68k}
profile=${2:?expected desktop, cdis or cdis-fastcall}
guest=${arch^^}
fastcall=n
case "$arch:$profile" in
    arm:desktop|m68k:desktop) defconfig=virt-$arch-desktop ;;
    arm:cdis|m68k:cdis) defconfig=virt-$arch-aspace ;;
    m68k:cdis-fastcall)
        defconfig=virt-m68k-aspace
        fastcall=y
        ;;
    *) echo "ci-native-graphics: unsupported profile $arch/$profile" >&2; exit 2 ;;
esac

out=logs/native-graphics-$arch-$profile
mkdir -p "$out"

run_profile() {
    git show -s --format='source %H%nparents %P' HEAD
    make distclean >/dev/null
    # Kbuild's distclean leaves nested build directories such as the OrthoTOS CMake tree.
    git clean -qfdx -- obj/
    make "${defconfig}_defconfig"

    if [ "$profile" = desktop ]; then
        cp .config "$out/effective.config"
        make -j2 all obj/desk/NATIVES.ACC
        python3 tools/test-native-desktop.py "$guest"
        if [ "$arch" = m68k ]; then
            make -j2 orthotos-boot-test obj/desk/CLASSIC.ACC
            python3 tools/test-native-desktop.py "$guest" --legacy-accessory
            make -j2 orthotos-boot-test ORTHOTOS_FASTCALL=ON
            python3 tools/test-native-desktop.py "$guest" --legacy-accessory
        fi
    else
        CONFIG_= FASTCALL="$fastcall" python3 - <<'PYCONFIG'
import os
import kconfiglib

config = kconfiglib.Kconfig()
config.load_config()
options = ["CONF_WITH_MMAP", "CONF_WITH_ELF_SHARED", "CONF_WITH_CDIS_SURFACES",
           "CONF_WITH_CUIS", "CONF_WITH_USER_CALLBACKS"]
if os.environ["FASTCALL"] == "y":
    options.append("CONF_WITH_MFASTCALL")
for name in options:
    config.syms[name].set_value(2)
    assert config.syms[name].str_value == "y", name
config.write_config()
PYCONFIG
        cp .config "$out/effective.config"
        make -j2 all obj/libvdi/SCENEN.TOS obj/libvdi/MODTEST.TOS obj/libvdi/probe.so
        python3 tools/test-cdis-native.py "$guest" --typed-vectors
        if [ "$arch" = m68k ]; then
            make -j2 obj/libvdi/SCENEF.TOS obj/libvdi/MODTEF.TOS obj/libvdi/fast/probe.so
            python3 tools/test-cdis-native.py "$guest" --fastcall --typed-vectors
        fi
    fi
}

run_profile 2>&1 | tee "$out/run.log"
