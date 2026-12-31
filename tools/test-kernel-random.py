#!/usr/bin/env python3
"""Run the hosted kernel randomness and virtio entropy lifecycle tests."""

import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


os.chdir(Path(__file__).resolve().parents[1])
with tempfile.TemporaryDirectory(prefix="ptos-kernel-random-") as directory:
    work = Path(directory)
    subprocess.run([
        sys.executable, "tools/genconfig.py", "--kconfig", "Kconfig",
        "--config", "configs/pc-x86_64_defconfig",
        "--header", str(work / "autoconf.h"), "--makefile", str(work / "auto.conf"),
    ], env={**os.environ, "CONFIG_": ""}, check=True)
    compiler = shlex.split(os.environ.get("HOSTCC", "cc"))
    common = [
        "-std=gnu90", "-O2", "-Wall", "-Wextra", "-Wundef", "-Werror",
        "-iquote", "include", "-iquote", "util", "-iquote", directory,
        "util/krandom.c", "util/krandom_blake2s.c", "util/krandom_chacha20.c",
    ]
    for name, sources in [
        ("kernel-random", ["tests/kernel_random.c", "util/krandom_kat.c"]),
        ("virtio-entropy", ["tests/virtio_rng_hosted.c", "bios/virtio_rng.c"]),
    ]:
        program = work / name
        subprocess.run(compiler + common + sources + ["-o", str(program)], check=True)
        subprocess.run([str(program)], check=True)
