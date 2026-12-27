# SPDX-License-Identifier: BSD-2-Clause-Patent
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
edk=$(realpath "${EDK2_DIR:-$root/../edk2}")
export WORKSPACE="$root" PACKAGES_PATH="$edk" EDK_TOOLS_PATH="$edk/BaseTools"
export CONF_PATH="$root/Conf"
mkdir -p "$CONF_PATH" "$root/Build"
export GCC_AARCH64_PREFIX=${GCC_AARCH64_PREFIX:-aarch64-linux-gnu-}

setup_edk_environment() {
    cd "$root"
    source "$edk/edksetup.sh"
}
