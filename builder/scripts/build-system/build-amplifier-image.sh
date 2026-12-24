#!/bin/bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Build the controller eMMC image. The two U-Boot environment slots are
# part of the board's qualified reserve, between the partition table and B.
set -euo pipefail
export LC_ALL=C

SCRIPT_DIR=$(dirname "$(realpath "${BASH_SOURCE[0]}")")
cd "$SCRIPT_DIR"
source "$SCRIPT_DIR/pkg-utils.sh"
source "$SCRIPT_DIR/recovery-image.sh"

UKAMA_ROOT=$(realpath ../../..)
UKAMA_OS="$UKAMA_ROOT/nodes/ukamaOS"
UKAMA_REPO_APP_PKG="$UKAMA_ROOT/build/pkgs"
UKAMA_REPO_LIB_PKG="$UKAMA_ROOT/build/libs"
COMMON_CONFIG_FILE="$UKAMA_ROOT/builder/boards/common.config"
AMPLIFIER_CONFIG_FILE="$UKAMA_ROOT/builder/boards/controller.config"
APP_CONFIGS_DIR="$UKAMA_ROOT/nodes/configs/apps"
BOOTSTRAP_SERVER=${BOOTSTRAP_SERVER:-dev.bootstrap.ukama.com}
ROOTFS_DIR="$SCRIPT_DIR/rootfs"
MISC_FILES_DIR="$SCRIPT_DIR/amplifier"
FIRMWARE_DIR="$UKAMA_OS/firmware"
BOOT1_BIN="$FIRMWARE_DIR/build/boot/at91bootstrap/at91bootstrap.bin"
KERNEL_SRC="$UKAMA_OS/kernel/linux"
BOOTCTL_DIR="$UKAMA_OS/distro/system/bootctl"
SELECTOR="$BOOTCTL_DIR/selectors/anode/build-selector.sh"
CROSS_COMPILE=${CROSS_COMPILE:-arm-linux-gnueabihf-}
AT91_CONFIG=${AT91_CONFIG:-sama5d27_ukama_emmc_uboot_defconfig}
UBOOT_CONFIG=${UBOOT_CONFIG:-sama5d27_ukama_anode_emmc_defconfig}

# Existing eMMC boot addresses from the ANode U-Boot board configuration.
export ANODE_MMC=${ANODE_MMC:-0}
export ANODE_ENV_SIZE=${ANODE_ENV_SIZE:-0x4000}
export ANODE_P1_START=${ANODE_P1_START:-1048576}
export ANODE_KERNEL=${ANODE_KERNEL:-0x22000000}
export ANODE_DTB=${ANODE_DTB:-0x21000000}

OUTPUT="$SCRIPT_DIR/ukama-amplifier-image.img"
LOOPDEV=""
APPS=()

log() {
    printf '%s: %s\n' "$1" "$2"
}

die() {
    log ERROR "$1" >&2
    exit 1
}

check_pre_requisite() {
    local cmd=""
    local key=""
    local config="$KERNEL_SRC/arch/arm/configs/ukama_anode_defconfig"

    if [ "$EUID" -ne 0 ]; then
        die "Run the amplifier image build as root with board settings set"
    fi
    for cmd in losetup sfdisk mkfs.vfat mkfs.ext4 mkswap truncate make bc flex \
               bison "${CROSS_COMPILE}gcc" mkimage readelf flock rsync \
               chroot cpio gzip mountpoint od cmp; do
        command -v "$cmd" >/dev/null || die "Missing $cmd"
    done

    if [ ! -f "$FIRMWARE_DIR/Makefile" ] || [ ! -f "$config" ]; then
        die "Initialize the ukamaOS kernel and firmware submodules"
    fi
    if [ ! -x "$ROOTFS_DIR/usr/sbin/bootctl" ]; then
        die "Build armv7 apps and rootfs with recovery support first"
    fi
    if ! readelf -h "$ROOTFS_DIR/usr/sbin/bootctl" |
            grep -E 'Machine: +ARM$' >/dev/null; then
        die "Build the armv7 rootfs before packaging the amplifier"
    fi
    if [ ! -f "$SELECTOR" ]; then
        die "Missing the bootctl ANode selector"
    fi

    # The selector checks all ranges and overlaps before using these values.
    for key in ANODE_ENV_START ANODE_ENV0 ANODE_ENV1 ANODE_RAMDISK; do
        if [ -z "${!key:-}" ]; then
            die "Supply the board's $key (see $SELECTOR --help)"
        fi
    done
    if [ "${ANODE_DEVICE:-/dev/mmcblk0}" != /dev/mmcblk0 ]; then
        die "This ANode image expects eMMC at /dev/mmcblk0"
    fi
}

build_emmc_firmware() {
    local envtool="$SELECTOR_OUT/fw_printenv"
    local build="$FIRMWARE_DIR/build"

    log INFO "Building AT91Bootstrap and the bootctl U-Boot selector"
    make -C "$FIRMWARE_DIR" TARGET=amplifier ROOTFSPATH="$build" \
        AT91CONFIG="$AT91_CONFIG" at91bootstrap
    [ -s "$BOOT1_BIN" ] || die "Missing eMMC bootstrap"

    # Use only the selector's U-Boot, envtools and matching device layout.
    ANODE_DEVICE=/dev/mmcblk0 CROSS_COMPILE="$CROSS_COMPILE" \
    UBOOT_CONFIG="$UBOOT_CONFIG" ANODE_INIT=/init \
    ANODE_A_KERNEL=/boot/zImage ANODE_A_DTB=/boot/ukama_anode.dtb \
    ANODE_B_KERNEL=zImage ANODE_B_DTB=ukama_anode.dtb \
    ANODE_B_RAMDISK=uInitrd \
        bash "$SELECTOR" "$FIRMWARE_DIR/u-boot" "$SELECTOR_OUT"

    readelf -h "$envtool" > "$WORK_DIR/header"
    grep -Eq 'Machine: +ARM$' "$WORK_DIR/header" || die "Expected ARM envtools"
    readelf -l "$envtool" > "$WORK_DIR/headers"
    if grep -q INTERP "$WORK_DIR/headers"; then
        die "ANode fw_printenv must be statically linked"
    fi
}

kernel_make() {
    make -C "$KERNEL_SRC" O="$KERNEL_OUT" ARCH=arm \
        CROSS_COMPILE="$CROSS_COMPILE" "$@"
}

build_kernel() {
    local config="$KERNEL_OUT/.config"
    local option=""
    local drivers=(BLK_DEV_INITRD RD_GZIP BLK_DEV_LOOP DEVTMPFS TMPFS
                   PROC_FS SYSFS EXT4_FS FAT_FS VFAT_FS NLS_CODEPAGE_437
                   NLS_ISO8859_1 SQUASHFS SQUASHFS_ZLIB MMC MMC_BLOCK
                   MMC_SDHCI MMC_SDHCI_PLTFM MMC_SDHCI_OF_AT91
                   WATCHDOG GPIO_WATCHDOG SAMA5D4_WATCHDOG)

    log INFO "Building the amplifier kernel with early storage drivers"
    kernel_make ukama_anode_defconfig
    for option in "${drivers[@]}"; do
        "$KERNEL_SRC/scripts/config" --file "$config" -e "$option"
    done
    "$KERNEL_SRC/scripts/config" --file "$config" \
        --set-val BLK_DEV_LOOP_MIN_COUNT 8 --set-str INITRAMFS_SOURCE ""
    kernel_make olddefconfig
    for option in "${drivers[@]}"; do
        grep -Fxq "CONFIG_$option=y" "$config" || die "Cannot enable $option"
    done
    kernel_make -j"$(nproc)" zImage modules dtbs
    kernel_make INSTALL_MOD_PATH="$KERNEL_OUT/modroot" modules_install
}

release_image() {
    local mount=""

    for mount in "$DATA_MNT" "$PRIMARY_MNT" "$BOOT_MNT"; do
        if mountpoint -q "$mount"; then
            umount "$mount" || return 1
        fi
    done
    if [ -n "$LOOPDEV" ]; then
        losetup -d "$LOOPDEV" || return 1
        LOOPDEV=""
    fi
}

cleanup() {
    if ! release_image; then
        log ERROR "Unmount failed, retaining $WORK_DIR" >&2
        return 1
    fi
    rm -rf -- "$WORK_DIR"
}

create_disk_image() {
    local start=$((ANODE_P1_START / 512))
    local size=$((28674 * 2048))
    local b_size=$((2048 * 2048))
    local a_size=$((8192 * 2048))
    local swap_size=$((1023 * 2048))
    local data_size=$((size - start - b_size - a_size - swap_size))

    if ((data_size < a_size + 2048 * 1024)); then
        die "DATA must fit a complete A image plus staging space"
    fi
    log INFO "Creating the 28 GiB B, A, DATA and swap image"
    truncate -s 28674MiB "$RAW_IMG"
    sfdisk "$RAW_IMG" <<EOF
label: dos
unit: sectors

start=$start, size=$b_size, type=c, bootable
start=$((start + b_size)), size=$a_size, type=83
start=$((start + b_size + a_size)), size=$data_size, type=83
start=$((size - swap_size)), size=$swap_size, type=82
EOF
    sfdisk --verify "$RAW_IMG"
    sfdisk --json "$RAW_IMG" > "$WORK_DIR/layout.json"
    jq -e --argjson start "$start" --argjson swap "$swap_size" '
        .partitiontable as $pt |
        $pt.label == "dos" and $pt.sectorsize == 512 and
        ($pt.partitions | length) == 4 and $pt.partitions[0].start == $start and
        $pt.partitions[3].type == "82" and $pt.partitions[3].size == $swap
    ' "$WORK_DIR/layout.json" >/dev/null
}

attach_image() {
    local part=""
    local wait=0

    LOOPDEV=$(losetup --find --show --partscan "$RAW_IMG")
    for part in "${LOOPDEV}p"{1,2,3,4}; do
        wait=0
        while [ ! -b "$part" ]; do
            ((wait < 50)) || die "Missing $part"
            sleep 0.1
            wait=$((wait + 1))
        done
    done
    mkfs.vfat -F32 -n UKAMA_B "${LOOPDEV}p1"
    mkfs.ext4 -F -L UKAMA_A -O '^64bit,^metadata_csum' "${LOOPDEV}p2"
    mkfs.ext4 -F -L UKAMA_DATA "${LOOPDEV}p3"
    mkswap -L swap "${LOOPDEV}p4"
    mkdir "$BOOT_MNT" "$PRIMARY_MNT" "$DATA_MNT"
    mount "${LOOPDEV}p1" "$BOOT_MNT"
    mount "${LOOPDEV}p2" "$PRIMARY_MNT"
    mount "${LOOPDEV}p3" "$DATA_MNT"
}

copy_rootfs() {
    local excludes=(
        '--exclude=/dev/*' '--exclude=/proc/*' '--exclude=/sys/*'
        '--exclude=/run/*' '--exclude=/tmp/*' --exclude=/boot
        --exclude=/lib/modules --exclude=/efi --exclude=/ukamarepo
        --exclude=/passive --exclude=/recovery --exclude=/data
        --exclude=/destroy --exclude=/enter-chroot
        --exclude=env.sh --exclude=setup.log
    )

    log INFO "Staging production on A"
    rsync -aAX "${excludes[@]}" "$ROOTFS_DIR/" "$PRIMARY_MNT/"
    mkdir -p "$PRIMARY_MNT"/{boot,dev,proc,sys,run,tmp,ukama/data,lib/modules}
    cp -a "$KERNEL_OUT/modroot/lib/modules/." "$PRIMARY_MNT/lib/modules/"
    rsync -aAX --exclude=ukama-bootcount --exclude=fw_env.config \
        "$MISC_FILES_DIR/" "$PRIMARY_MNT/"
    install -m 0755 "$SELECTOR_OUT/fw_printenv" "$PRIMARY_MNT/usr/sbin/"
    ln -sfn fw_printenv "$PRIMARY_MNT/usr/sbin/fw_setenv"
    install -m 0644 "$SELECTOR_OUT/fw_env.config" "$PRIMARY_MNT/etc/"

    cat > "$PRIMARY_MNT/etc/fstab" <<'EOF'
/dev/mmcblk0p2 /           ext4  rw,errors=remount-ro     0 0
/dev/mmcblk0p3 /ukama/data ext4  rw,nosuid,nodev,noexec  0 0
/dev/mmcblk0p4 none        swap  sw,nofail               0 0
tmpfs          /tmp        tmpfs mode=1777,nosuid,nodev  0 0
EOF
}

# The DEV01 selector reads zImage and DTB from the selected partition.
# A boots without an external ramdisk, so put the same /init in its kernel.
install_boot_files() {
    local boot="$KERNEL_OUT/arch/arm/boot"
    local dtb="$boot/dts/microchip/ukama_anode.dtb"
    local archive="$KERNEL_OUT/ukama.cpio.gz"
    local release=""

    log INFO "Installing protected recovery files"
    cp "$BOOT1_BIN" "$BOOT_MNT/BOOT.BIN"
    cp "$SELECTOR_OUT/u-boot.bin" "$BOOT_MNT/"
    cp "$boot/zImage" "$dtb" "$BOOT_MNT/"
    cp "$dtb" "$PRIMARY_MNT/boot/"

    bash "$SCRIPT_DIR/arm-initramfs.sh" anode "$PRIMARY_MNT" "$BOOT_MNT"
    mv "$BOOT_MNT/ukama-initramfs.gz" "$archive"
    mkimage -A arm -O linux -T ramdisk -C gzip -n Ukama \
        -d "$archive" "$BOOT_MNT/uInitrd"

    release=$(cat "$KERNEL_OUT/include/config/kernel.release")
    "$KERNEL_SRC/scripts/config" --file "$KERNEL_OUT/.config" \
        --set-str INITRAMFS_SOURCE "$archive"
    kernel_make olddefconfig
    kernel_make -j"$(nproc)" zImage
    grep -Fxq "CONFIG_INITRAMFS_SOURCE=\"$archive\"" "$KERNEL_OUT/.config" ||
        die "Missing built-in production initramfs"
    grep -Fxq "$release" "$KERNEL_OUT/include/config/kernel.release" ||
        die "Kernel module release changed during build"
    cp "$boot/zImage" "$PRIMARY_MNT/boot/"
}

check_boot_files() {
    local kernel_size=0
    local dtb_size=0
    local ramdisk_size=0
    local file=""

    for file in BOOT.BIN u-boot.bin zImage ukama_anode.dtb uInitrd \
                recovery.squashfs; do
        [ -s "$BOOT_MNT/$file" ] || die "Missing boot file: $file"
    done
    mkimage -l "$BOOT_MNT/uInitrd"
    dtb_size=$(stat -c %s "$BOOT_MNT/ukama_anode.dtb")
    ramdisk_size=$(stat -c %s "$BOOT_MNT/uInitrd")
    for file in "$BOOT_MNT/zImage" "$PRIMARY_MNT/boot/zImage"; do
        kernel_size=$(stat -c %s "$file")
        if ((ANODE_KERNEL < ANODE_DTB + dtb_size &&
             ANODE_DTB < ANODE_KERNEL + kernel_size)); then
            die "Kernel and DTB load regions overlap"
        fi
    done
    kernel_size=$(stat -c %s "$BOOT_MNT/zImage")
    if ((ANODE_RAMDISK < ANODE_KERNEL + kernel_size &&
         ANODE_KERNEL < ANODE_RAMDISK + ramdisk_size)); then
        die "Ramdisk and kernel load regions overlap"
    fi
    if ((ANODE_RAMDISK < ANODE_DTB + dtb_size &&
         ANODE_DTB < ANODE_RAMDISK + ramdisk_size)); then
        die "Ramdisk and DTB load regions overlap"
    fi
}

# Run the target tools in a private tree containing only regular files.
# Never pass the deployed fw_env.config or a host device to factory init.
init_environment() {
    local seed="$WORK_DIR/seed"
    local id="$seed/proc/sys/kernel/random"
    local tools="$seed/usr/sbin"
    local size=$((ANODE_ENV_SIZE))

    log INFO "Initializing the redundant eMMC boot records"
    mkdir -p "$tools" "$seed"/{etc,run,lib} "$id"
    cp "$PRIMARY_MNT/usr/sbin/bootctl" "$SELECTOR_OUT/fw_printenv" "$tools/"
    ln -s fw_printenv "$tools/fw_setenv"
    cp -L "$PRIMARY_MNT"/lib/ld-musl-*.so.1 "$seed/lib/"
    cp -a "$PRIMARY_MNT"/lib/libc.musl-*.so.1 "$seed/lib/"
    cp "$SELECTOR_OUT"/env[01].bin "$seed/"
    printf 'ukama.board=anode\n' > "$seed/proc/cmdline"
    cat /proc/sys/kernel/random/uuid > "$id/boot_id"
    printf '/env0.bin 0x0 0x%x\n/env1.bin 0x0 0x%x\n' "$size" "$size" \
        > "$seed/etc/fw_env.config"

    chroot "$seed" /usr/sbin/bootctl init "$UKAMA_RELEASE"
    chroot "$seed" /usr/sbin/bootctl status > "$WORK_DIR/status"
    grep -Fxq 'mode=ready' "$WORK_DIR/status"
    grep -Fxq 'tries=2' "$WORK_DIR/status"
    grep -Fxq "release=$UKAMA_RELEASE" "$WORK_DIR/status"

    # init advances the second slot to 2. Keep an initialized copy in
    # slot 0 with serial 1. Byte four is outside the environment CRC.
    if [ "$(od -An -tu1 -j4 -N1 "$seed/env1.bin")" -ne 2 ]; then
        die "Expected U-Boot to initialize the second environment"
    fi
    cp "$seed/env1.bin" "$seed/env0.bin"
    printf '\001' | dd of="$seed/env0.bin" bs=1 seek=4 \
        conv=notrunc status=none
    chroot "$seed" /usr/sbin/bootctl status > "$WORK_DIR/mirrored"
    cmp "$WORK_DIR/status" "$WORK_DIR/mirrored"
}

write_environment() {
    local seed="$WORK_DIR/seed"
    local slot=""
    local offset=0
    local size=$((ANODE_ENV_SIZE))

    for slot in env0.bin env1.bin; do
        if [ "$slot" = env0.bin ]; then
            offset=$((ANODE_ENV0))
        else
            offset=$((ANODE_ENV1))
        fi
        [ "$(stat -c %s "$seed/$slot")" -eq "$size" ] ||
            die "Invalid environment size for $slot"
        dd if="$seed/$slot" of="$RAW_IMG" bs=512 seek=$((offset / 512)) \
            conv=notrunc,fsync status=none
        cmp -n "$size" "$seed/$slot" "$RAW_IMG" 0 "$offset"
    done
}

setup_network() {
    local rootfs="$1"

    cat > "${rootfs}/etc/dhcpcd.conf" <<EOF
hostname
clientid
persistent
option domain_name_servers, domain_name, domain_search, host_name
option classless_static_routes
option interface_mtu
require dhcp_server_identifier
EOF
    ln -sfn /etc/init.d/loopback "${rootfs}/etc/runlevels/boot/loopback"
    ln -sfn /etc/init.d/ntpd "${rootfs}/etc/runlevels/default/ntpd"
}

setup_serial_console() {
    local rootfs="$1"

    if ! grep -q '^ttyS0:' "${rootfs}/etc/inittab"; then
        echo 'ttyS0::respawn:/sbin/getty -L 115200 ttyS0 vt100' \
            >> "${rootfs}/etc/inittab"
    fi
}

setup_noded_sysfs() {
    local rootfs="$1"

    cat > "${rootfs}/etc/init.d/ukama-sysfs" <<'EOF'
#!/sbin/openrc-run

description="Link noded sysfs data into /tmp/sys"

depend() {
    need localmount
    after bootmisc
    before starterd
}

start() {
    ebegin "Linking /tmp/sys to /ukama/mocksysfs/sys"
    if [ -d /ukama/mocksysfs/sys ]; then
        rm -rf /tmp/sys
        ln -sfn /ukama/mocksysfs/sys /tmp/sys
    fi
    eend 0
}
EOF
    chmod 0755 "${rootfs}/etc/init.d/ukama-sysfs"
    ln -sfn /etc/init.d/ukama-sysfs "${rootfs}/etc/runlevels/boot/ukama-sysfs"
    mkdir -p "${rootfs}/ukama/mocksysfs"
    ln -sfn /sys "${rootfs}/ukama/mocksysfs/sys"
}

deploy_to_rootfs() {
    local rootfs="$1"
    local app=""

    log INFO "Deploying apps/libs + manifest into ${rootfs}"

    # Ensure the Starter package and log directories exist.
    mkdir -p "${rootfs}/ukama/apps/pkgs" \
        "${rootfs}/ukama/logs" \
        "${rootfs}/ukama/state/starterd/log-spool" \
        "${rootfs}/lib"

    copy_all_apps      "$UKAMA_REPO_APP_PKG" "${rootfs}/ukama/apps/pkgs"
    copy_required_libs "$UKAMA_REPO_LIB_PKG" "${rootfs}/lib"
    create_manifest_file "${rootfs}/ukama/manifest.json" "${APPS[@]}"

    mkdir -p "${rootfs}/ukama/configs/metricsd" \
        "${rootfs}/ukama/configs/aggregator"
    for app in bootstrap meshd notifyd femd; do
        cp -r "${APP_CONFIGS_DIR}/${app}" "${rootfs}/ukama/configs/"
    done
    cp "${APP_CONFIGS_DIR}/metricsd/amplifier_config.toml" \
        "${rootfs}/ukama/configs/metricsd/config.toml"
    cp -r "${APP_CONFIGS_DIR}/metricsd/anode" \
        "${rootfs}/ukama/configs/metricsd/"
    cp "${APP_CONFIGS_DIR}/aggregator/anode_config.toml" \
        "${rootfs}/ukama/configs/aggregator/config.toml"

    echo "${BOOTSTRAP_SERVER}" > "${rootfs}/ukama/bootstrap"
}

main() {
    recovery_config anode "$UKAMA_ROOT"
    check_pre_requisite
    get_enabled_apps "$COMMON_CONFIG_FILE" "$AMPLIFIER_CONFIG_FILE"
    [ "${#APPS[@]}" -gt 0 ] || die "No apps enabled"

    exec 9<"$SCRIPT_DIR"
    flock -n 9 || die "Another builder is using this checkout"
    WORK_DIR=$(mktemp -d "$SCRIPT_DIR/.anode.XXXXXXXX")
    SELECTOR_OUT="$WORK_DIR/selector"
    KERNEL_OUT="$WORK_DIR/kernel"
    RAW_IMG="$WORK_DIR/image.img"
    BOOT_MNT="$WORK_DIR/boot"
    PRIMARY_MNT="$WORK_DIR/primary"
    DATA_MNT="$WORK_DIR/data"
    trap cleanup EXIT
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 143' TERM

    build_emmc_firmware
    build_kernel
    create_disk_image
    attach_image
    copy_rootfs
    setup_serial_console "$PRIMARY_MNT"
    setup_network "$PRIMARY_MNT"
    setup_noded_sysfs "$PRIMARY_MNT"
    deploy_to_rootfs "$PRIMARY_MNT"
    install_boot_files
    bash "$SCRIPT_DIR/recovery-image.sh" \
        anode "$UKAMA_ROOT" "$PRIMARY_MNT" "$BOOT_MNT" "$DATA_MNT"
    check_boot_files
    init_environment
    sync
    release_image
    write_environment

    # Legacy partition tarballs would omit the environment reserve.
    mv -fT "$RAW_IMG" "$OUTPUT"
    log SUCCESS "Amplifier eMMC image ready: $OUTPUT"
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    main "$@"
fi
