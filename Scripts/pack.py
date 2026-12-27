# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pack Navi DTBs for the payload's read-only ELF segment."""

from pathlib import Path
import re
import subprocess
import sys


def pack(paths):
    bundle = bytearray()
    owners = {}
    for path in paths:
        data = path.read_bytes()
        if not 40 <= len(data) <= 1048576 or int.from_bytes(data[4:8], "big") != len(data):
            raise ValueError(f"{path}: invalid DTB size")
        compatible = subprocess.check_output(
            ["fdtget", path, "/", "compatible"], text=True
        ).split()
        skus = [s for s in compatible if re.fullmatch(r"google,navi-sku[0-9]+", s)]
        if "google,navi" not in compatible or not skus:
            raise ValueError(f"{path}: expected a Navi DTB with SKU compatibles")
        for sku in skus:
            if sku in owners:
                raise ValueError(f"{sku} appears in both {owners[sku]} and {path}")
            owners[sku] = path
        bundle.extend(data)
        bundle.extend(bytes(-len(data) % 8))

    # Keep the DTBs between the payload workspace and the firmware.
    bundle.extend(bytes(8))
    if not owners or len(bundle) > 0x1000000:
        raise ValueError("expected up to 16 MiB of Navi DTBs")
    return bundle


if __name__ == "__main__":
    sys.stdout.buffer.write(pack(map(Path, sys.argv[1:])))
