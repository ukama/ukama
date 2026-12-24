#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Called by the three hardware image builders. No live disk selection here.
# Keep this UUID fixed across COM releases. Recovery checks full A images.
COM_A_UUID=d574a9c5-00b9-4b30-80b3-a0dfb5c02cbc

recovery_error() {
    echo "Recovery image: $*" >&2
    return 1
}

recovery_config() {
    local board=$1
    local repo=$2
    local system=$repo/nodes/ukamaOS/distro/system
    local release=${UKAMA_RELEASE:-}
    local LC_ALL=C
    local tool=""
    local part=""
    local required_tools=(cc make rsync jq date mksquashfs unsquashfs)

    case "$board" in
        com) required_tools+=(grub-editenv) ;;
        cnode|anode) ;;
        *) recovery_error "Unknown board $board"; return 1 ;;
    esac
    for tool in "${required_tools[@]}"; do
        if ! command -v "$tool" >/dev/null; then
            recovery_error "Install $tool on the build host"
            return 1
        fi
    done
    for part in bootctl healthd recovery starterd; do
        if [ ! -f "$system/$part/Makefile" ]; then
            recovery_error "Missing $system/$part/Makefile"
            return 1
        fi
    done
    if [ ! -f "$system/starterd/src/backend.c" ]; then
        recovery_error "Apply the DEV07 node drop before building images"
        return 1
    fi

    # Pick the ID once. Boot state and both roots must use the same value.
    if [ -z "$release" ]; then
        release=$(date -u "+dev-$board-%Y%m%dT%H%M%SZ") || return 1
    fi
    if [[ ! $release =~ ^[a-zA-Z0-9_+][a-zA-Z0-9_.+-]{0,126}$ ]]; then
        recovery_error "Invalid UKAMA_RELEASE"
        return 1
    fi
    export UKAMA_RELEASE="$release"
}

compile_com() {
    local repo=$1
    local root=$2
    local src=$repo/nodes/ukamaOS/distro/system
    local path=""
    local build=$repo/builder/scripts/build-system/build-recovery.sh

    path=$(mktemp -d "$root/tmp/ukama.XXXXXXXX")
    mkdir -p "$path/system" "$path/platform/sys/inc"
    cp "$src/../platform/sys/inc/usys_services.h" "$path/platform/sys/inc/"
    cp "$build" "$path/"
    rsync -a --exclude=build --exclude='*.o' --exclude='*.a' \
        "$src"/{bootctl,healthd,starterd,recovery} "$path/system/"
    chroot "$root" /bin/bash "${path#"$root"}/build-recovery.sh" \
        com "${path#"$root"}/system" "$COM_A_UUID"
    rm -rf -- "$path"
}

# Use the real encoder on a newly formatted DATA filesystem. Never initialize
# state on boot. A corrupt or missing record must still select recovery.
factory_state() {
    local board=$1
    local src=$2
    local data=$3
    local work=$4
    local editor=""

    install -d -m 0700 "$data"/{identity,recovery,boot}
    if [ "$board" = anode ]; then
        # ANode seeds its redundant U-Boot environment in the image builder.
        return
    fi
    if [ "$board" = com ]; then
        editor=$(command -v grub-editenv)
        "$editor" "$data/boot/grubenv" create
        chmod 0600 "$data/boot/grubenv"
    fi

    mkdir -p "$work/proc/sys/kernel/random" "$work/run"
    printf 'ukama.board=%s\n' "$board" >"$work/proc/cmdline"
    cat /proc/sys/kernel/random/boot_id >"$work/proc/sys/kernel/random/boot_id"
    cp -R "$src/bootctl"/{Makefile,inc,src} "$work/"
    make -C "$work" UKAMA_CONFIG=/dev/null BOARD="$board" \
        DATA_DIR="$data" PROC_DIR="$work/proc" RUN_DIR="$work/run" \
        GRUB_EDITENV="$editor" CC=cc AR=ar bootctl
    "$work/bootctl" init "$UKAMA_RELEASE"
    "$work/bootctl" status >"$work/status"
    grep -Fxq "release=$UKAMA_RELEASE" "$work/status"
    grep -Fxq "board=$board" "$work/status"
    grep -Fxq 'mode=ready' "$work/status"
    grep -Fxq 'tries=2' "$work/status"
}

install_identity() {
    local root=$1
    local conf=$1/etc/ukama

    install -d "$conf" "$root/ukama/data"
    ln -sfn data/identity/nodeid "$root/ukama/nodeid"
    # A reused staging tree may contain settings from a previous build.
    rm -f "$conf"/{backend.env,backend-ca.pem,recovery.pub}
    rm -f "$conf"/{release-id,recovery-mode}
    : >"$conf/backend.env"
    printf 'standby\n' >"$conf/recovery-mode"
    printf '%s\n' "$UKAMA_RELEASE" >"$conf/release-id"
}

enable_unit() {
    local root=$1
    local unit=$2
    local system=$root/etc/systemd/system
    local wants=$system/multi-user.target.wants

    if [ -d "$root/etc/runlevels" ]; then
        test -x "$root/etc/init.d/$unit"
        ln -sfn "/etc/init.d/$unit" "$root/etc/runlevels/default/$unit"
    else
        test -s "$system/$unit.service"
        install -d "$wants"
        ln -sfn "../$unit.service" "$wants/$unit.service"
    fi
}

# Starter rejects a recovery-enabled app without a local service port.
check_manifest() {
    local root=$1
    local services=$2
    local name=""

    jq -r '
        [.spaces[].apps[]] as $apps |
        if ($apps | length) != ($apps | unique_by(.name) | length) then
            error("Duplicate application in manifest")
        else
            $apps[] | select(.health.enabled and
                (.health.recoveryMode // "never") != "never") |
                (.service // .name)
        end
    ' "$root/ukama/manifest.json" >"$services"

    while IFS= read -r name; do
        if ! awk -v name="$name" '
            $2 ~ /^[0-9]+\/tcp$/ {
                if ($1 == name) found = 1
                for (i = 3; i <= NF && $i !~ /^#/; i++) {
                    if ($i == name) found = 1
                }
            }
            END { exit !found }
        ' "$root/etc/services"; then
            recovery_error "No TCP service for $name in /etc/services"
            return 1
        fi
    done <"$services"
}

prepare_production() {
    local root=$1
    local passwd=$root/etc/shadow

    test -x "$root/usr/sbin/healthd"
    test -x "$root/usr/sbin/bootctl"
    test -s "$root/ukama/manifest.json"
    test -s "$root/usr/share/ukama/rescue/usr/sbin/recovery"
    install_identity "$root"
    install -d "$root/ukama/init/starter" "$root/ukama/state/starterd"
    # A reused Alpine staging tree may still contain the old debug logins.
    sed -i -E 's/^(root|ukama):[^:]*:/\1:!:/' "$passwd"
    rm -f "$root"/etc/sudoers.d/{ukama,wheel} "$root/etc/doas.d/doas.conf"
    rm -f "$root/etc/shadow-"
    enable_unit "$root" healthd
}

recovery_systemd() {
    local root=$1
    local units=$root/etc/systemd/system
    local unit=""
    local options=nofail,nodev,nosuid,noexec,x-systemd.device-timeout=10s

    for unit in starterd ukama-sysfs ssh sshd ssh-keygen; do
        rm -f "$units"/*.wants/"$unit.service" "$units/$unit.service"
    done
    rm -f "$units"/*.wants/ssh.socket "$units/ssh.service.requires/"*
    ln -sfn /dev/null "$units/ssh.service"
    ln -sfn /dev/null "$units/ssh.socket"
    rm -f "$root/etc/machine-id" "$root/var/lib/dbus/machine-id"
    : >"$root/etc/machine-id"
    cat >"$root/etc/fstab" <<EOF
LABEL=UKAMA_DATA /ukama/data ext4 $options 0 0
tmpfs /tmp tmpfs mode=1777,nodev,nosuid 0 0
tmpfs /var tmpfs mode=0755,nodev,nosuid 0 0
EOF
}

recovery_openrc() {
    local root=$1
    local etc=$root/etc
    local unit=""

    for unit in starterd ukama-sysfs sshd ukama-bootcount femEnable; do
        rm -f "$etc"/runlevels/*/"$unit" "$etc/init.d/$unit"
    done
    # /run, DATA, /dev, /sys and /proc arrive from the ARM initramfs.
    # Keep DHCP and NTP independent of the applications installed on A.
    : >"$etc/fstab"
    printf 'hostname\nclientid\noption domain_name_servers\n' \
        >"$etc/dhcpcd.conf"
    ln -sfn /run/resolv.conf "$etc/resolv.conf"
    ln -sfn /proc/mounts "$etc/mtab"
    rm -rf -- "${root:?}/var" "${root:?}/tmp"
    ln -s /run/var "$root/var"
    ln -s /run/tmp "$root/tmp"
}

pack_recovery() {
    local board=$1
    local root=$2
    local boot=$3
    local rescue=$4
    local stage=$root/usr/share/ukama/rescue
    local image=$boot/recovery.squashfs
    local skip=(
        /ukama /boot /dev /proc /sys /run /tmp /root /home /opt
        /var/cache /var/log /var/tmp /var/lib/apt /var/lib/dpkg
        /usr/share/ukama/rescue /usr/share/doc /usr/share/man
        /usr/include /usr/src /usr/lib/gcc /usr/libexec/gcc
        /usr/local/go /etc/ssh /sbin/starter.d /usr/sbin/starter.d
        /lost+found /media /mnt /efi /ukamarepo
    )

    # No packages, production config, log spool or subscriber data on B.
    mkdir "$rescue"
    rsync -aHx --numeric-ids "${skip[@]/#/--exclude=}" "$root/" "$rescue/"
    rsync -a "$stage/" "$rescue/"
    rm -rf -- "$stage"
    install -d "$rescue"/{ukama/data,boot,dev,proc,sys,run,tmp,root,media,mnt}
    install_identity "$rescue"
    if [ "$board" = com ]; then
        recovery_systemd "$rescue"
    else
        recovery_openrc "$rescue"
    fi
    enable_unit "$rescue" healthd
    enable_unit "$rescue" recovery
    mksquashfs "$rescue" "$image" -noappend -comp gzip -no-progress
    unsquashfs -s "$image" >/dev/null
}

stage_recovery() {
    local board=$1
    local repo=$2
    local root=$3
    local boot=$4
    local data=$5
    local src=$repo/nodes/ukamaOS/distro/system
    local staging=""

    recovery_config "$board" "$repo"
    if [ "$(realpath -e "$root")" = / ] || ! mountpoint -q "$boot" ||
       ! mountpoint -q "$data" || [ "$root" = "$boot" ] ||
       [ "$root" = "$data" ] || [ "$boot" = "$data" ]; then
        recovery_error "Expected separate image roots, boot and DATA"
        return 1
    fi
    if [ -e "$data/boot" ] || [ -e "$data/identity" ] ||
       [ -e "$data/recovery" ] || [ -e "$boot/recovery.squashfs" ]; then
        recovery_error "Expected a freshly formatted image"
        return 1
    fi
    staging=$(mktemp -d)
    trap 'rm -rf -- "$staging"' EXIT
    echo "Building $board release $UKAMA_RELEASE (recovery on standby)"
    check_manifest "$root" "$staging/services"
    factory_state "$board" "$src" "$data" "$staging"
    prepare_production "$root"
    printf '%s\n' "$board" >"$root/etc/ukama/board"
    pack_recovery "$board" "$root" "$boot" "$staging/root"
    rm -rf -- "$staging"
    trap - EXIT
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    set -euo pipefail
    if [ "$1" = compile ]; then
        [ "$2" = com ]
        compile_com "$3" "$4"
    else
        stage_recovery "$@"
    fi
fi
