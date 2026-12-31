#!/usr/bin/env python3
"""Run the hosted kernel randomness conformance and lifecycle tests."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


os.chdir(Path(__file__).resolve().parents[1])
with tempfile.TemporaryDirectory(prefix="ptos-kernel-random-") as directory:
    compiler = shlex.split(os.environ.get("HOSTCC", "cc"))
    program = Path(directory) / "kernel-random"
    subprocess.run(compiler + [
        "-std=gnu90", "-O2", "-Wall", "-Wextra", "-Werror",
        "-iquote", "include", "-iquote", "util",
        "tests/kernel_random.c", "util/krandom.c", "util/krandom_kat.c",
        "util/krandom_blake2s.c", "util/krandom_chacha20.c",
        "-o", str(program),
    ], check=True)
    subprocess.run([str(program)], check=True)
