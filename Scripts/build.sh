#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eo pipefail
source "$(dirname "$0")/environment.sh"
dtbdir=${DTB_DIR:-$root/../navi-linux/kernel/arch/arm64/boot/dts/mediatek}
target=${TARGET:-DEBUG}
if (( $# == 0 )); then
    set -- "$dtbdir"/mt8196-rauru-navi-sku*.dtb
fi
fv="Build/Navi/${target}_GCC/FV"
mkdir -p "$root/$fv"
python3 "$root/Scripts/pack.py" "$@" >"$root/$fv/navi.dtbs"

setup_edk_environment
build -a AARCH64 -t GCC -p Platform/Google/Rauru/Navi.dsc -b "$target" -n "${JOBS:-8}"
(
    cd "$fv"
    "${GCC_AARCH64_PREFIX}as" -o payload.o <<'ASM'
.section .firmware,"ax"
.incbin "NAVI.fd"
.section .dtb,"a"
.incbin "navi.dtbs"
ASM
    "${GCC_AARCH64_PREFIX}ld" -T /dev/stdin -o navi.elf payload.o <<'LD'
ENTRY(payload)
PHDRS {
  firmware PT_LOAD FLAGS(5);
  tree PT_LOAD FLAGS(4);
}
SECTIONS {
  .dtb 0xf0000000 : { *(.dtb) } :tree
  .firmware 0xf1000000 : { payload = .; *(.firmware) } :firmware
}
ASSERT(SIZEOF(.firmware) == 0x800000, "unexpected FD size")
LD
    rm payload.o
)
python3 "$root/Scripts/check.py" "$fv/navi.elf" "$fv/navi.dtbs"
echo "$fv/navi.elf"
