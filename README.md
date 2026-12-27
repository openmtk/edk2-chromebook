# Google Rauru / Navi coreboot payload

With an AArch64 GCC toolchain and `device-tree-compiler` installed,
build [OpenMTK edk2](https://github.com/openmtk/edk2) and the payload
from the `edk2-chromebook` root.

```sh
git clone -b chromebook-arm64 https://github.com/openmtk/edk2 ../edk2
git -C ../edk2 submodule update --init
make -C ../edk2/BaseTools -j8
DTB_DIR=/path/to/compiled/navi/dtbs Scripts/build.sh
```

Set `TARGET=RELEASE` for a release build. Use
`Build/Navi/{DEBUG,RELEASE}_GCC/FV/navi.elf` as the coreboot payload.
The payload selects the DTB using the SKU ID from coreboot.
