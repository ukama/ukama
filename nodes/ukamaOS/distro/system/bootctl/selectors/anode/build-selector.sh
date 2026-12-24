#!/usr/bin/env bash

# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -euo pipefail

here=$(realpath -e "$(dirname "$0")")

usage() {
    cat <<'HELP'
Usage: build-selector.sh UBOOT_SOURCE NEW_OUTPUT_DIR

Set ANODE_MMC (U-Boot number) and ANODE_DEVICE (Linux eMMC device).
In bytes, supply ANODE_ENV_START, ANODE_ENV0, ANODE_ENV1, ANODE_ENV_SIZE
and ANODE_P1_START. The station must reserve both slots below P1.
ANODE_KERNEL, ANODE_DTB and ANODE_RAMDISK are board RAM load addresses.
Verify the loaded images fit separately in usable RAM before deployment.

Override CROSS_COMPILE, UBOOT_CONFIG, ANODE_ENVTOOL or ANODE_MKENVIMAGE
as required. ANODE_A_KERNEL, ANODE_A_DTB, ANODE_B_KERNEL, ANODE_B_DTB,
ANODE_B_RAMDISK and ANODE_INIT select paths inside the A and B images.

This builds the deployed eMMC U-Boot, factory environment pair, envtools
and fw_env.config. No device is written. Initialize the factory image
with bootctl init RELEASE before starting normal boots.
HELP
}

fail() {
    echo "ANode: $*" >&2
    exit 1
}

# Build in a disposable copy. All locations are board inputs, in bytes.
# ENV_START..P1_START must be exclusively reserved by the eMMC layout.
number() {
    local key="$1"
    local value="${!key:-}"

    [[ "$value" =~ ^(0x[0-9a-fA-F]{1,8}|[1-9][0-9]{0,9}|0)$ ]] ||
        fail "supply a measured $key"
    ((value <= 0xffffffff)) || fail "out of range: $key"
    printf -v "$key" '%u' "$value"
}

check_layout() {
    local key=""
    local value=0

    for key in ANODE_ENV_START ANODE_ENV0 ANODE_ENV1 ANODE_ENV_SIZE \
               ANODE_P1_START ANODE_KERNEL ANODE_DTB ANODE_RAMDISK; do
        number "$key"
        value=${!key}
        ((value > 0 && value % 512 == 0)) || fail "unaligned $key"
    done
    number ANODE_MMC
    ((ANODE_MMC <= 9)) || fail "invalid eMMC device"
    [[ ${ANODE_DEVICE:-} =~ ^/dev/mmcblk[0-9]+$ ]] ||
        fail "set ANODE_DEVICE to the Linux eMMC block device"

    ((ANODE_ENV_SIZE >= 2048 && ANODE_ENV_SIZE <= 65536)) ||
        fail "unsupported environment size"
    ((ANODE_ENV_START <= ANODE_ENV0)) || fail "environment outside reserve"
    ((ANODE_ENV0 + ANODE_ENV_SIZE <= ANODE_ENV1)) ||
        fail "environment slots overlap"
    ((ANODE_ENV1 + ANODE_ENV_SIZE <= ANODE_P1_START)) ||
        fail "environment overlaps B"
    ((ANODE_KERNEL != ANODE_DTB && ANODE_KERNEL != ANODE_RAMDISK &&
      ANODE_DTB != ANODE_RAMDISK)) || fail "duplicate RAM addresses"
}

configure() {
    local redundant=SYS_REDUNDAND_ENVIRONMENT
    local device=SYS_MMC_ENV_DEV
    local part=SYS_MMC_ENV_PART
    local option=""
    local yes=()
    local no=()
    local symbols=""

    if grep -q '^config ENV_REDUNDANT$' env/Kconfig; then
        redundant=ENV_REDUNDANT
    fi
    if grep -q '^config ENV_MMC_DEVICE_INDEX$' env/Kconfig; then
        device=ENV_MMC_DEVICE_INDEX
    fi
    if grep -q '^config ENV_MMC_EMMC_HW_PARTITION$' env/Kconfig; then
        part=ENV_MMC_EMMC_HW_PARTITION
    fi
    yes=(ENV_IS_IN_MMC "$redundant" CMD_MMC CMD_EXT4 CMD_FAT CMD_SAVEENV
         CMD_BOOTZ CMDLINE CMD_PART OF_LIBFDT LEGACY_IMAGE_FORMAT)
    no=(ENV_IS_IN_FAT ENV_IS_IN_EXT4 ENV_IS_NOWHERE ENV_MMC_USE_DT
        ENV_MMC_USE_SW_PARTITION ENV_REDUNDANT_UPGRADE BOOTCOUNT_LIMIT
        ENV_IMPORT_FDT USE_PREBOOT)
    {
        printf 'CONFIG_%s=y\n' "${yes[@]}"
        printf '# CONFIG_%s is not set\n' "${no[@]}"
        printf 'CONFIG_%s=%s\n' "$device" "$ANODE_MMC" "$part" 0
        printf 'CONFIG_ENV_OFFSET=0x%x\n' "$ANODE_ENV0"
        printf 'CONFIG_ENV_OFFSET_REDUND=0x%x\n' "$ANODE_ENV1"
        printf 'CONFIG_ENV_SIZE=0x%x\n' "$ANODE_ENV_SIZE"
    } > ukama.config

    make "$defconfig"
    symbols=$(sed -En 's/^(# )?CONFIG_([A-Z0-9_]+).*/\2/p' ukama.config |
              paste -sd '|')
    sed -Ei "/^(# )?CONFIG_($symbols)(=| )/d" .config
    cat ukama.config >> .config
    make olddefconfig

    # Fail if this vendor version silently discarded a required setting.
    while read -r option; do
        if [[ "$option" == CONFIG_* ]]; then
            grep -Fqx "$option" .config || fail "unsupported $option"
        fi
    done < ukama.config
    for option in "${no[@]}"; do
        if grep -qx "CONFIG_$option=y" .config; then
            fail "disable $option"
        fi
    done
    [[ $(grep -c '^CONFIG_ENV_IS_IN_.*=y$' .config) == 1 ]] ||
        fail "only the raw MMC environment is supported"
}

image_path() {
    local key="$1"
    local value="${!key:-$2}"

    [[ "$value" =~ ^[A-Za-z0-9_./+-]+$ ]] || fail "invalid $key"
    [[ "$value" != *..* ]] || fail "invalid $key"
    printf '#define %s "%s"\n' "$key" "$value"
}

install_hook() {
    local file=common/main.c

    [[ -f "$file" && ! -L "$file" ]] || fail "unexpected U-Boot main"
    install -m 0644 "$here/anode-boot.h" common/
    {
        printf '#define ANODE_P1_START %s\n' "$((ANODE_P1_START / 512))"
        printf '#define ANODE_MMC "%s"\n' "$ANODE_MMC"
        printf '#define ANODE_ROOT "%sp2"\n' "$ANODE_DEVICE"
        printf '#define ANODE_KERNEL "0x%x"\n' "$ANODE_KERNEL"
        printf '#define ANODE_DTB "0x%x"\n' "$ANODE_DTB"
        printf '#define ANODE_RAMDISK "0x%x"\n' "$ANODE_RAMDISK"
        image_path ANODE_INIT /init
        image_path ANODE_A_KERNEL /boot/zImage
        image_path ANODE_A_DTB /boot/ukama_anode.dtb
        image_path ANODE_B_KERNEL zImage
        image_path ANODE_B_DTB ukama_anode.dtb
        image_path ANODE_B_RAMDISK uInitrd
    } > common/anode-config.h

    # Run before preboot, bootcmd or any removable-media scan.
    awk '
        /^void .*main_loop\(void\)/ {
            print "#include \"anode-boot.h\""
            main++
        }
        { print }
        /^[ \t]+cli_init\(\);/ && main == 1 {
            print "\tanode_boot();"
            hook++
        }
        END {
            if (main != 1 || hook != 1) exit 1
        }
    ' "$file" > "$file.new" || fail "unsupported U-Boot main loop"
    mv "$file.new" "$file"
}

# Emit build artifacts only. The station verifies the layout before flashing.
factory_files() {
    local offset=0
    local mkenv="${ANODE_MKENVIMAGE:-tools/mkenvimage}"
    local envtool="${ANODE_ENVTOOL:-tools/env/fw_printenv}"

    install -m 0644 common/anode-config.h u-boot.bin "$out/"
    install -m 0755 "$envtool" "$out/fw_printenv"
    ln -s fw_printenv "$out/fw_setenv"
    for offset in "$ANODE_ENV0" "$ANODE_ENV1"; do
        printf '%s 0x%x 0x%x\n' "$ANODE_DEVICE" "$offset" "$ANODE_ENV_SIZE"
    done > "$out/fw_env.config"
    printf 'ukama_factory=unprovisioned\n' > ukama.env
    "$mkenv" -r -s "$ANODE_ENV_SIZE" -o "$out/env0.bin" ukama.env
    cp "$out/env0.bin" "$out/env1.bin"

    # Adjacent serials distinguish the slots. Byte four is outside the CRC.
    printf '\001' | dd of="$out/env0.bin" bs=1 seek=4 conv=notrunc
    printf '\000' | dd of="$out/env1.bin" bs=1 seek=4 conv=notrunc
}

if [[ ${1:-} == --help ]]; then
    usage
    exit 0
fi
[[ $# == 2 ]] || fail "expected UBOOT_SOURCE NEW_OUTPUT_DIR"
src=$(realpath -e "$1")
out=$(realpath -m "$2")
defconfig=${UBOOT_CONFIG:-sama5d27_ukama_anode_emmc_defconfig}
[[ "$defconfig" =~ ^[a-zA-Z0-9_]+_defconfig$ ]] || fail "invalid defconfig"
[[ -f "$src/env/Kconfig" ]] || fail "provide vendor U-Boot source"
[[ ! -e "$out" && "$out/" != "$src/"* ]] || fail "use a new output path"
check_layout
export ARCH=arm CROSS_COMPILE="${CROSS_COMPILE:-arm-linux-gnueabihf-}"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cp -a "$src/." "$work/"
cd "$work"
make mrproper
configure
install_hook
make
make HOSTLDFLAGS=-static envtools
mkdir "$out"
factory_files
