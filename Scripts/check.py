# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check a Navi coreboot ELF against its DTB bundle and firmware volume."""

from pathlib import Path
from struct import unpack_from
import sys


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check(path, bundle):
    data = path.read_bytes()
    require(data.startswith(b"\x7fELF\x02\x01"), "expected little-endian ELF64")
    kind, arch, _, entry, phoff = unpack_from("<HHIQQ", data, 16)
    stride, count = unpack_from("<HH", data, 54)
    require((kind, arch, entry) == (2, 183, 0xF1000000), "unexpected machine or entry")
    require(stride == 56 and count == 2, "expected two program headers")
    segments = {}
    for index in range(count):
        typ, flags, off, va, pa, size, mem, _ = unpack_from(
            "<II6Q", data, phoff + stride * index
        )
        require(typ == 1 and va == pa and size == mem, "invalid load segment")
        require(off + size <= len(data), "truncated payload")
        segments[pa] = (flags, data[off:off + size])

    require(segments.get(0xF0000000) == (4, bundle.read_bytes()), "DTB bundle mismatch")
    fd = (path.parent / "NAVI.fd").read_bytes()
    require(segments.get(entry) == (5, fd), "firmware mismatch")
    require(len(fd) == 0x800000 and fd[40:44] == b"_FVH", "invalid FD")
    branch, = unpack_from("<I", fd)
    require(branch >> 26 == 5, "missing AArch64 branch at FV reset vector")
    dest = entry + (branch & 0x03ffffff) * 4
    fvmap = (path.parent / "FVMAIN_COMPACT.Fv.map").read_text()
    require(f"EntryPoint=0x{dest:010x}," in fvmap, "branch does not target SEC")


if __name__ == "__main__":
    check(Path(sys.argv[1]), Path(sys.argv[2]))
