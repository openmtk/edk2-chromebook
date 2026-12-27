#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Test SEC through BDS on QEMU virt. Keep this build separate from board images.
set -eo pipefail
source "$(dirname "$0")/environment.sh"
dtbdir=${DTB_DIR:-$root/../navi-linux/kernel/arch/arm64/boot/dts/mediatek}
dtbdir=$(realpath "$dtbdir")
sku=${1:-1}
setup_edk_environment
tmp=$(mktemp -d Build/smoke.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT
build -a AARCH64 -t GCC -p Platform/Google/Rauru/Navi.dsc -D QEMU_TEST=TRUE -b DEBUG -n "${JOBS:-8}"
tree="$tmp/navi.dtbs"
python3 "$root/Scripts/pack.py" "$dtbdir"/mt8196-rauru-navi-sku*.dtb >"$tree"
python3 - "$tmp/lbio" "$sku" <<'PY'
import struct
import sys
from pathlib import Path

ram = struct.pack("<IIQQI", 1, 28, 0x40000000, 0xc0000000, 1)
fb = struct.pack("<IIQIII9B3x", 18, 40, 0x60000000, 1024, 768, 4096,
                 32, 16, 8, 8, 8, 0, 8, 24, 8)
gpio = struct.pack("<6I16s", 19, 40, 1, 121, 1, 0, b"EC interrupt")
board = struct.pack("<IIQIII", 0x40, 28, 0, 0, 0, int(sys.argv[2]))
records = ram + fb + gpio + board
def checksum(data):
    value = sum(struct.unpack(f"<{len(data)//2}H", data))
    while value > 65535:
        value = (value & 65535) + (value >> 16)
    return ~value & 65535

header = bytearray(struct.pack("<4s5I", b"LBIO", 24, 0, len(records), checksum(records), 4))
struct.pack_into("<I", header, 8, checksum(header))
Path(sys.argv[1]).write_bytes(header + records)
PY
"${GCC_AARCH64_PREFIX}as" -o "$tmp/stub.o" <<'ASM'
ldr x0, =0x41000000
ldr x1, =0xf1000000
br x1
ASM
"${GCC_AARCH64_PREFIX}objcopy" -O binary "$tmp/stub.o" "$tmp/stub"
log=Build/NaviTest/serial.log
timeout -k 2 50 qemu-system-aarch64 -M virt,virtualization=on,gic-version=3 \
    -cpu cortex-a72 -m 3072 -nographic -nodefaults -serial stdio \
    -device loader,file="$tmp/stub",addr=0x42000000,cpu-num=0 \
    -device loader,file="$tmp/lbio",addr=0x41000000 \
    -device loader,file=Build/NaviTest/DEBUG_GCC/FV/NAVI.fd,addr=0xf1000000 \
    -device loader,file="$tree",addr=0xf0000000 >"$log" 2>&1 || [[ $? == 124 ]]
for marker in 'Navi SEC' "google,navi-sku$sku" 'Navi DTB: Success' 'InstallProtocolInterface: 9042A9DE-' 'Shell>'; do
    grep -q "$marker" "$log" || { tail -20 "$log"; exit 1; }
done
if grep -q 'ASSERT\|Synchronous Exception' "$log"; then exit 1; fi
echo "UEFI shell reached. Log saved to $log"
