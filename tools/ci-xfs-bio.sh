#!/bin/bash
# Run one existing XFS BIO and ext2 profile in a native QEMU runner.
# Usage: tools/ci-xfs-bio.sh x32|arm|m68k
#        tools/ci-xfs-bio.sh m68k-fastcall FREEMINT_BOOT_ROM_TREE
set -euo pipefail

profile=${1:?expected x32, arm, m68k or m68k-fastcall}
target=$profile
fastcall=n
case "$profile" in
    x32) defconfig=pc-x86_64; kernel=pc-x86_64.efi ;;
    arm) defconfig=virt-arm-aspace; kernel=virt-arm.elf ;;
    m68k|m68k-fastcall)
        defconfig=virt-m68k-aspace
        kernel=virt-m68k.elf
        target=m68k
        if [ "$profile" = m68k-fastcall ]; then
            fastcall=y
            freemint_rom_tree=${2:?expected the pinned FreeMiNT boot ROM tree}
        fi
        ;;
    *) echo "ci-xfs-bio: unknown profile $profile" >&2; exit 2 ;;
esac

out=logs/xfs-bio-$profile
mkdir -p "$out"
git show -s --format='source %H%nparents %P' HEAD
# Make parses dependency files even for distclean. Clear interrupted objects first.
git clean -qfdx -- obj/
make distclean >/dev/null
make "${defconfig}_defconfig"
CONFIG_= FASTCALL="$fastcall" python3 - <<'PYCONFIG'
import os
import kconfiglib

conf = kconfiglib.Kconfig()
conf.load_config()
options = ["CONF_WITH_XFS_BIO", "CONF_WITH_XFS_TEST", "CONF_WITH_XFS_BIO_TEST"]
if os.environ["FASTCALL"] == "y":
    options.append("CONF_WITH_MFASTCALL")
for option in options:
    conf.syms[option].set_value(2)
    assert conf.syms[option].tri_value == 2, option
conf.write_config()
PYCONFIG
cp .config "$out/bio.config"
make -j2

if [ "$fastcall" = y ]; then
    # FreeMiNT's independent FAT driver boots the pinned pre-cutover ST ROM.
    # The protected kernel on the other side is the image just built above.
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    cp "$kernel" "$work/ptos.elf"
    curl -fsSL --retry 3 https://github.com/freemint/freemint/releases/download/freemint-1_18_0/freemint-1.18.0.zip -o "$work/mint.zip"
    echo "66e27bce41e53e0745d2f489c6266532fdab269b67e1b842535874e2a9486d5e  $work/mint.zip" | sha256sum -c
    unzip -p "$work/mint.zip" freemint/auto/mint000.prg > "$work/MINT000.PRG"
    m68k-unknown-ptos-prgelf-gcc -m68000 -mmintelf -Os -Wall -Werror tests/xfs/freemint_interchange.c -o "$work/INIT.TOS"
    make -C "$freemint_rom_tree" atari256_defconfig
    make -C "$freemint_rom_tree" -j2 COUNTRY=us UNIQUE=us
    python3 tools/test-xfs-bio-boot.py "$target" "$work/ptos.elf" --freemint \
        "$work/MINT000.PRG" "$work/INIT.TOS" "$freemint_rom_tree/ptos256us.img"
else
    python3 tools/test-xfs-bio-boot.py "$target" "$kernel"
fi

CONFIG_= python3 - <<'PYCONFIG'
import kconfiglib

conf = kconfiglib.Kconfig()
conf.load_config()
assert conf.syms["CONF_WITH_EXT2"].str_value == "y"
for option in ("CONF_WITH_SHUTDOWN", "CONF_WITH_REGRESSION_TESTS", "CONF_WITH_RAMFS"):
    conf.syms[option].set_value("y")
    assert conf.syms[option].str_value == "y", option
for option in ("CONF_WITH_XFS_BIO_TEST", "CONF_WITH_XFS_TEST", "CONF_WITH_X86_64_MEMTEST"):
    if option in conf.syms:
        conf.syms[option].set_value("n")
conf.write_config()
PYCONFIG
cp .config "$out/ext2.config"
make -j2 all obj/ext2-probe.prg
python3 tools/test-ext2-boot.py "$target" "$kernel" obj/ext2-probe.prg --rev0
python3 tools/test-ext2-boot.py "$target" "$kernel" obj/ext2-probe.prg --root-only
python3 tools/test-ext2-boot.py "$target" "$kernel" obj/ext2-probe.prg --mounts-only
