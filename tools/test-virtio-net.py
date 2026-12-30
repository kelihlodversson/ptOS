#!/usr/bin/env python3
"""Exercise virtio-net and the shared virtio code with a hosted transport."""

import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

import kconfiglib


os.chdir(Path(__file__).resolve().parents[1])
os.environ["CONFIG_"] = ""
with tempfile.TemporaryDirectory(prefix="ptos-virtio-net-") as directory:
    work = Path(directory)
    config = kconfiglib.Kconfig("tools/hosted-Kconfig", warn_to_stderr=False)
    config.load_config("configs/pc-x86_64_defconfig")
    config.load_config("tools/hosted-legacy-profile.config", replace=False)
    config.syms["CONF_WITH_PCI"].set_value(2)
    config.write_config(str(work / "config"))
    subprocess.run([
        sys.executable, "tools/genconfig.py", "--kconfig", "tools/hosted-Kconfig",
        "--config", str(work / "config"), "--header", str(work / "autoconf.h"),
        "--makefile", str(work / "auto.conf"),
    ], check=True)
    compiler = shlex.split(os.environ.get("HOSTCC", "cc"))
    program = work / "virtio-net"
    subprocess.run(compiler + [
        "-fno-builtin", "-std=gnu90", "-O2", "-Wall", "-Wextra", "-Werror",
        "-ffunction-sections", "-fdata-sections", "-iquote", directory,
        "-iquote", "include", "-Iinclude/arch/x86_64", "-idirafter", "include",
        "tests/virtio_net_hosted.c", "-Wl,--gc-sections",
        "-o", str(program),
    ], check=True)
    subprocess.run([str(program)], check=True)
