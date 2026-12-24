#!/bin/bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Build from the target root. The machine building the image can be x86.
set -euo pipefail

SCRIPT_DIR=$(dirname "$(realpath "$0")")
SYSTEM=$SCRIPT_DIR/../../../nodes/ukamaOS/distro/system
BOARD=$1
ROOT=$(realpath "$2")
BOOT=$(realpath "$3")
WORK=$(mktemp -d)
INIT=$WORK/initramfs
trap 'rm -rf -- "$WORK"' EXIT

copy_binary() {
    local binary=$1

    # BusyBox and bootctl normally need just the Alpine musl loader.
    readelf -d "$ROOT/$binary" > "$WORK/dynamic"
    if grep NEEDED "$WORK/dynamic" | grep -v 'libc\.musl-'; then
        echo "Unexpected library dependency in $binary" >&2
        exit 1
    fi
    install -m 0755 "$ROOT/$binary" "$INIT/$binary"
}

copy_module() {
    local path=$1
    local file=${path##*/}
    local name=${file%%.ko*}.ko
    local dest=$INIT/lib/modules/$name

    if [ -e "$dest" ]; then
        return
    fi

    case "$file" in
        *.ko)     cp "$path" "$dest" ;;
        *.ko.xz)  xz -dc "$path" > "$dest" ;;
        *.ko.zst) zstd -dc "$path" > "$dest" ;;
        *.ko.gz)  gzip -dc "$path" > "$dest" ;;
        *)        echo "Unknown module format: $file" >&2; exit 1 ;;
    esac
    printf '/lib/modules/%s\n' "$name" >> "$INIT/modules"
}

# kernel8 on CM4/CM5 can ship filesystem and watchdog drivers as modules.
# Resolve them on the build machine, then load in dependency order at boot.
pi_modules() {
    local versions=("$ROOT"/lib/modules/*-v8+)
    local release=${versions[0]##*/}
    local module=""
    local action=""
    local path=""
    local _args=""

    if [ "${#versions[@]}" -ne 1 ] || [ ! -d "${versions[0]}" ]; then
        echo "Expected exactly one kernel8 module directory" >&2
        exit 1
    fi
    mkdir "$WORK/modprobe.d"
    for module in ext4 vfat nls_cp437 nls_iso8859_1 loop squashfs \
                  bcm2835_wdt; do
        modprobe -C "$WORK/modprobe.d" -d "$ROOT" -S "$release" \
            --show-depends "$module" > "$WORK/deps"
        while read -r action path _args; do
            if [ "$action" = insmod ]; then
                copy_module "$path"
            fi
        done < "$WORK/deps"
    done
}

pi_selector() {
    local selector=$SYSTEM/bootctl/selectors/cnode/init
    local hash=""
    local root=""
    local budget=${CNODE_RECOVERY_MIB:-384}
    local size=0

    # B is cached on /run before DATA is opened. Leave room for the kernel
    # and OpenRC on a 1 GiB CM4, and allow larger modules to set a budget.
    size=$(stat -c %s "$BOOT/recovery.squashfs")
    if [[ ! $budget =~ ^[1-9][0-9]{0,3}$ ]] ||
       ((size == 0 || size > budget * 1024 * 1024)); then
        echo "Check CNODE_RECOVERY_MIB ($budget), B has $size bytes" >&2
        exit 1
    fi
    hash=$(sha256sum "$BOOT/recovery.squashfs")
    printf '%s  /run/recovery.squashfs\n' "${hash%% *}" \
        > "$INIT/recovery.sha256"

    # Use an absolute name so ash cannot prefer its switch_root applet.
    sed 's|exec switch_root |exec /bin/switch_root |' "$selector" > "$INIT/init"
    chmod 0755 "$INIT/init"
    for root in production rescue; do
        if ! grep -Fq "exec /bin/switch_root /$root " "$INIT/init"; then
            echo "Unexpected bootctl selector for /$root" >&2
            exit 1
        fi
    done
    copy_binary usr/sbin/bootctl
    pi_modules
}

build_initramfs() {
    local applet=""

    mkdir -p "$INIT"/{bin,dev,lib/modules,proc,run,sys,ukama/data}
    mkdir -p "$INIT"/{production,rescue,usr/sbin}
    cp -L "$ROOT"/lib/ld-musl-*.so.1 "$INIT/lib/"
    cp -a "$ROOT"/lib/libc.musl-*.so.1 "$INIT/lib/"
    copy_binary bin/busybox
    for applet in sh mount umount mkdir chroot cat insmod losetup \
                  reboot sleep sync cp grep rm setsid touch wc sha256sum \
                  chmod ln; do
        ln -s busybox "$INIT/bin/$applet"
    done

    install -m 0755 "$SCRIPT_DIR/arm-switch-root" "$INIT/bin/switch_root"
    case "$BOARD" in
        cnode)
            pi_selector
            ;;
        anode)
            # The amplifier kernel builds the early drivers in.
            install -m 0755 "$SCRIPT_DIR/arm-init" "$INIT/init"
            ;;
        *)
            echo "Unsupported ARM board: $BOARD" >&2
            exit 1
            ;;
    esac

    cd "$INIT"
    find . -print0 | cpio --null -o -H newc --owner=0:0 > "$WORK/init.cpio"
    gzip -n -c "$WORK/init.cpio" > "$BOOT/ukama-initramfs.gz"
}

build_initramfs
