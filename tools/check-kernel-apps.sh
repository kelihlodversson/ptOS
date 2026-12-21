#!/bin/sh
# Check the actual linker inputs, including builds that use LTO.
set -eu

grep -qx 'LOAD obj/bios.o' emutos.map || {
    echo 'Cannot identify native kernel inputs in emutos.map' >&2
    exit 1
}
objects='gemstart|geminit|gemsuper|deskstart|deskmain|cmdmain|emucon_image'
if grep -E "^LOAD obj/($objects)\.o$" emutos.map; then
    echo 'Found an unexpected built-in user interface in the kernel' >&2
    exit 1
fi
if grep -E '^LOAD .*[/](vdi_(gdos|sfont|ftsystem|speedo)\.o|libfreetype\.a)$|[[:space:]]FT_Init_FreeType$' emutos.map; then
    echo 'Found scalable font code in the kernel' >&2
    exit 1
fi

if grep -qx '#define MACHINE_VIRT_M68K 1' obj/autoconf.h &&
   grep -qx '#define CONF_WITH_ELF_SHARED 1' obj/autoconf.h &&
   grep -qx '#define CONF_WITH_BINFMT 1' obj/autoconf.h; then
    nm --defined-only virt-m68k.elf > obj/virt-m68k-kernel.sym
    if grep -E ' (GSX_ENTRY|vditrap|linea_vars|linea_init|phys_work|vdi_v[[:alnum:]_]*|normal_blit|bit_blt|FT_[[:alnum:]_]+)$' obj/virt-m68k-kernel.sym; then
        echo 'Found retired graphics code in the virt-m68k kernel' >&2
        exit 1
    fi
fi
