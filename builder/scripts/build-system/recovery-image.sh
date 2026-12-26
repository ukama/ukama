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
    local required_tools=(cc make rsync jq date tar readelf)

    required_tools+=(mksquashfs unsquashfs)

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
    if ! grep -q 'backend_check_in(' "$system/starterd/inc/backend.h"; then
        recovery_error "Apply the DEV07 r2 node drop before building images"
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

# A and DATA are mounted separately here. Check the link text without
# following it into the empty DATA mount point on A.
check_factory_inventory() {
    local board=$1
    local root=$2
    local factory=$3/factory
    local mock=$root/ukama/mocksysfs
    local file=""
    local schemas=()

    case "$board" in
        com)   schemas=(com trx mask) ;;
        cnode) schemas=(cnode) ;;
        anode) schemas=(ctrl fe1 fe2) ;;
        *) return 1 ;;
    esac

    [[ $(stat -c '%u:%g:%a' "$factory") = 0:0:700 ]] || return 1
    for file in "$root/ukama" "$mock" "$mock/mfgdata" "$factory/schema"; do
        [[ -d $file && ! -L $file ]] || return 1
    done
    for file in "$factory"/{sys,flash-attempt,fem-band}; do
        [[ ! -e $file && ! -L $file ]] || return 1
    done
    for file in "${schemas[@]}"; do
        file="$factory/schema/$file.json"
        [[ -f $file && ! -L $file ]] || return 1
        [[ $(stat -c %h "$file") = 1 ]] || return 1
        jq -e '
            (.moduleConfig | type == "array" and length > 0) and
            .moduleInfo.deviceCount == (.moduleConfig | length)
        ' "$file" >/dev/null || return 1
    done

    [[ $(readlink "$mock/sys") = ../data/factory/sys ]] || return 1
    [[ $(readlink "$mock/mfgdata/schema") = ../../data/factory/schema ]] ||
        return 1
    if [ "$board" = anode ]; then
        jq -e '
            [.spaces[].apps[] | select(.name == "femd") | .env] |
            length == 1 and
            .[0].FEM_BAND_FILE == "/ukama/data/factory/fem-band" and
            (.[0] | has("FEM_BAND") | not)
        ' "$root/ukama/manifest.json" >/dev/null
    else
        [[ $(readlink "$root/ukama/flash-attempt") = \
            data/factory/flash-attempt ]]
    fi
}

# Only the schema templates belong in a blank image. Microfactory generates
# the per-device inventory and writes the band when it provisions the board.
stage_inventory() {
    local board=$1
    local root=$2
    local data=$3
    local mock=$root/ukama/mocksysfs
    local schema=$mock/mfgdata/schema
    local dir=""

    for dir in "$root/ukama" "$mock" "$mock/mfgdata" "$schema"; do
        if [ ! -d "$dir" ] || [ -L "$dir" ]; then
            recovery_error "Expected a local directory at $dir"
            return 1
        fi
    done
    # The flashers bind the generator kit here with A mounted read-only.
    mkdir -p "$root/mnt" || return 1
    mkdir -m 0700 "$data/factory" || return 1
    mv -T "$schema" "$data/factory/schema" || return 1
    ln -sT ../../data/factory/schema "$schema" || return 1
    ln -sT ../data/factory/sys "$mock/sys" || return 1
    if [ "$board" != anode ]; then
        ln -sT data/factory/flash-attempt "$root/ukama/flash-attempt" ||
            return 1
    fi
    check_factory_inventory "$board" "$root" "$data" ||
        recovery_error "Invalid $board factory inventory layout"
}

install_identity() {
    local root=$1
    local conf=$1/etc/ukama

    install -d "$conf" "$root/ukama/data"
    ln -sfn data/identity/nodeid "$root/ukama/nodeid"
    # A reused staging tree may contain settings from a previous build.
    rm -f "$conf"/{backend.env,backend.url,backend-ca.pem,recovery.pub}
    rm -f "$conf"/{release-id,recovery-mode}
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

# Starter needs local health ports. Lookout and B use the same Mesh ports.
check_manifest() {
    local root=$1
    local services=$2
    local name=""

    jq -r '
        [.spaces[].apps[]] as $apps |
        if ($apps | length) != ($apps | unique_by(.name) | length) then
            error("Duplicate application in manifest")
        elif ([$apps[].name] | index("lookoutd")) == null then
            error("Lookout is required for software update reports")
        else
            "bootstrap-remote", "remote", "mesh", "ukama",
            "starter", "node", "lookout",
            ($apps[] | select(.health.enabled and
                (.health.recoveryMode // "never") != "never") |
                (.service // .name))
        end
    ' "$root/ukama/manifest.json" >"$services"

    while IFS= read -r name; do
        if ! awk -v name="$name" '
            $2 ~ /^[0-9]+\/tcp$/ && $2+0 > 0 && $2+0 <= 65535 {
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

# The tag names the archive. VERSION names the directory inside it.
# Extract only the executable, never the production configuration or state.
recovery_app() {
    local board=$1
    local root=$2
    local rescue=$3
    local name=$4
    local binary=$5
    local dest=$rescue/usr/sbin/$binary
    local tag=""
    local archive=""
    local version=""
    local loader=""

    tag=$(jq -r --arg name "$name" --arg cmd "sbin/$binary" '
        .spaces[] | select(.name == "boot") | .apps[] |
        select(.name == $name and .cmd == $cmd) | .tag
    ' "$root/ukama/manifest.json")
    if [[ ! $tag =~ ^[a-zA-Z0-9][a-zA-Z0-9_.+-]*$ ]]; then
        recovery_error "Check the boot entry and package tag for $name"
        return 1
    fi
    archive="$root/ukama/apps/pkgs/${name}_$tag.tar.gz"
    version=$(tar -xOzf "$archive" --wildcards --no-wildcards-match-slash \
        "${name}_*/VERSION")
    if [[ ! $version =~ ^[a-zA-Z0-9][a-zA-Z0-9_.+-]*$ ]]; then
        recovery_error "Invalid VERSION in $archive"
        return 1
    fi
    tar -xOzf "$archive" "${name}_$version/sbin/$binary" >"$dest"
    chmod 0755 "$dest"

    case "$board" in
        com)   loader=/lib/ld-musl-x86_64.so.1 ;;
        cnode) loader=/lib/ld-musl-aarch64.so.1 ;;
        anode) loader=/lib/ld-musl-armhf.so.1 ;;
    esac
    if ! LC_ALL=C readelf -lW "$dest" | grep -F "interpreter: $loader]" \
            >/dev/null; then
        recovery_error "Wrong executable for $board in $archive"
        return 1
    fi
    # COM and CNode have standalone dependency checks. ANode already runs
    # the target tools in a chroot to initialize the U-Boot environment.
    if [ "$board" = anode ]; then
        chroot "$rescue" "$loader" --list "/usr/sbin/$binary" >/dev/null
    fi
}

install_recovery_mesh() {
    local board=$1
    local root=$2
    local rescue=$3
    local scripts=""
    local conf=$rescue/etc/ukama

    scripts=$(dirname "${BASH_SOURCE[0]}")
    if [ "$board" = com ]; then
        # Only Alpine apps use this runtime on Ubuntu.
        install -d "$rescue/opt/ukama/runtime"
        cp -a "$root/opt/ukama/runtime/lib" "$rescue/opt/ukama/runtime/"
    fi
    recovery_app "$board" "$root" "$rescue" bootstrap bootstrap
    recovery_app "$board" "$root" "$rescue" meshd mesh.d
    install -m 0755 "$scripts/recovery-mesh" "$rescue/usr/sbin/"

    # Bootstrap otherwise falls back to a built-in host on malformed input.
    if ! awk -F. '
        NR != 1 || !length || length > 253 { exit 1 }
        {
            for (i = 1; i <= NF; i++) {
                if (length($i) > 63 || $i !~ /^[A-Za-z0-9-]+$/ ||
                    $i ~ /^-|-$/) exit 1
            }
        }
        END { if (NR != 1) exit 1 }
    ' "$root/ukama/bootstrap"; then
        recovery_error "Expected a hostname or IPv4 address in BOOTSTRAP_SERVER"
        return 1
    fi
    install -m 0644 "$root/ukama/bootstrap" "$rescue/ukama/"
    ln -s /run/ukama/org "$rescue/ukama/org"
    cat >"$conf/bootstrap.toml" <<'EOF'
[config]
node-id-file="/ukama/nodeid"
org-file="/run/ukama/org"
mesh-config="/etc/ukama/mesh.toml"
EOF
    cat >"$conf/mesh.toml" <<'EOF'
[local-config]
remote-ip-file="/run/ukama/ip_file"
local-hostname="127.0.0.1"
EOF
}

# Also used on the mounted read-only images by the offline validators.
check_recovery_mesh() {
    local root=$1
    local rescue=$2
    local conf=$rescue/etc/ukama
    local bin=$rescue/usr/sbin

    if ! grep -aFq -- '--once' "$bin/bootstrap" ||
       ! grep -aFq '/node/v1/recovery/nodes/' "$bin/recovery"; then
        recovery_error "Rebuild Bootstrap and the rootfs with DEV07 r2"
        return 1
    fi
    cmp -s "$root/etc/services" "$rescue/etc/services" || return 1
    cmp -s "$root/ukama/bootstrap" "$rescue/ukama/bootstrap" || return 1
    test "$(readlink "$rescue/ukama/nodeid")" = data/identity/nodeid ||
        return 1
    test "$(readlink "$rescue/ukama/org")" = /run/ukama/org || return 1
    grep -Fxq 'node-id-file="/ukama/nodeid"' "$conf/bootstrap.toml" ||
        return 1
    grep -Fxq 'org-file="/run/ukama/org"' "$conf/bootstrap.toml" || return 1
    grep -Fxq 'mesh-config="/etc/ukama/mesh.toml"' "$conf/bootstrap.toml" ||
        return 1
    grep -Fxq 'remote-ip-file="/run/ukama/ip_file"' "$conf/mesh.toml"
}

recovery_systemd() {
    local root=$1
    local units=$root/etc/systemd/system
    local unit=""
    local options=nofail,nodev,nosuid,noexec,x-systemd.device-timeout=10s

    grep -Fxq 'ExecStart=/usr/sbin/healthd B --active' "$units/healthd.service"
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
    cat >"$units/recovery-mesh.service" <<'EOF'
[Unit]
Description=Ukama recovery communications
After=recovery.service

[Service]
Type=simple
ExecStart=/usr/sbin/recovery-mesh
Restart=always
RestartSec=15s

[Install]
WantedBy=multi-user.target
EOF
}

recovery_openrc() {
    local root=$1
    local etc=$root/etc
    local unit=""

    grep -Fxq 'command_args="B --active"' "$etc/init.d/healthd"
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

    # Recovery reaches the Mesh forwarder on loopback.
    test -x "$etc/init.d/loopback"
    ln -sfn /etc/init.d/loopback "$etc/runlevels/boot/loopback"
    cat >"$etc/init.d/recovery-mesh" <<'EOF'
#!/sbin/openrc-run

description="Ukama recovery communications"
supervisor="supervise-daemon"
command="/usr/sbin/recovery-mesh"
respawn_delay=15
respawn_max=0

depend() {
    after loopback recovery
}
EOF
    chmod 0755 "$etc/init.d/recovery-mesh"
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

    # No production packages, log spool or subscriber data on B.
    mkdir "$rescue"
    rsync -aHx --numeric-ids "${skip[@]/#/--exclude=}" "$root/" "$rescue/"
    # A and B healthd units can have identical sizes and timestamps.
    rsync -a --ignore-times "$stage/" "$rescue/"
    install -d "$rescue"/{ukama/data,boot,dev,proc,sys,run,tmp,root,media,mnt}
    install_identity "$rescue"
    install_recovery_mesh "$board" "$root" "$rescue"
    if [ "$board" = com ]; then
        recovery_systemd "$rescue"
    else
        recovery_openrc "$rescue"
    fi
    enable_unit "$rescue" healthd
    enable_unit "$rescue" recovery
    enable_unit "$rescue" recovery-mesh
    check_recovery_mesh "$root" "$rescue"
    mksquashfs "$rescue" "$image" -noappend -comp gzip -no-progress
    unsquashfs -s "$image" >/dev/null
    rm -rf -- "$stage"
}

# Keep the cleanup trap and its staging directory in the same shell.
stage_recovery() (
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
    if [ -e "$data/factory" ] || [ -L "$data/factory" ] ||
       [ -e "$data/boot" ] || [ -e "$data/identity" ] ||
       [ -e "$data/recovery" ] || [ -e "$boot/recovery.squashfs" ]; then
        recovery_error "Expected a freshly formatted image"
        return 1
    fi
    staging=$(mktemp -d)
    trap 'rm -rf -- "$staging"' EXIT
    echo "Building $board release $UKAMA_RELEASE with Mesh recovery"
    check_manifest "$root" "$staging/services"
    factory_state "$board" "$src" "$data" "$staging"
    prepare_production "$root"
    stage_inventory "$board" "$root" "$data"
    printf '%s\n' "$board" >"$root/etc/ukama/board"
    pack_recovery "$board" "$root" "$boot" "$staging/root"
)

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    set -euo pipefail
    if [ "$1" = compile ]; then
        [ "$2" = com ]
        compile_com "$3" "$4"
    else
        stage_recovery "$@"
    fi
fi
