#!/bin/bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -e

# Initialize variables
SERVICE_NAME=""
SERVICE_CMD=""
SERVICE_ARGS=""
ARCH=""
VERSION=""
MIRROR=""

UKAMA_ROOT="/ukamarepo"
UKAMA_REPO_APP_PKG="${UKAMA_ROOT}/build/pkgs"

LOG_FILE=/setup.log
NODE_ID="uk-sa12-4567-a1"

# Logging function
log_message() {
    log "INFO" "$(date '+%Y-%m-%d %H:%M:%S') - [RootFS: $VERSION] $1"
}

# Function to show usage
usage() {
    echo "Usage: $0 -n NAME -c COMMAND -a ARGS -A ARCH -V VERSION -M MIRROR"
    echo "  -n   Service name"
    echo "  -c   Service command"
    echo "  -a   Service arguments (optional)"
    exit 1
}

log() {
    local type="$1"
    local message="$2"
    local timestamp
    local file_name
    local func_name
    local color
    local reset="\033[0m"

    timestamp=$(date +"%Y-%m-%d %H:%M:%S")
    file_name=$(basename "${BASH_SOURCE[1]}")
    func_name="${FUNCNAME[1]}"

    # Set color based on log type
    case "$type" in
        INFO)
            color="\033[1;34m" # Blue
            ;;
        SUCCESS)
            color="\033[1;32m" # Green
            ;;
        WARNING)
            color="\033[1;33m" # Yellow
            ;;
        ERROR)
            color="\033[1;31m" # Red
            ;;
        *)
            color="$reset" # Default (no color)
            ;;
    esac

    printf "%s %b%s%b %s:%s \"%s\"\n" "$timestamp" "$color" "$type" \
        "$reset" "$file_name" "$func_name" "$message" | tee -a "$LOG_FILE"
}

LOG_EXEC() {
    log "EXEC" "$*"
    "$@" >>"$LOG_FILE" 2>&1
    if [[ $? -ne 0 ]]; then
        log "ERROR" "Command failed: $*"
        exit 1
    fi
}

check_command() {
    command -v "$1" >/dev/null 2>&1 || {
        log "ERROR" "Command '$1' not found. Please install it."
        exit 1
    }
}

install_starter_app() {
    log "INFO" "Installing starter.d"

    # the folder inside the package is versioned, so strip it
    local tmp=/tmp/starterd_pkg
    rm -rf "$tmp" && mkdir -p "$tmp"
    tar -zxf "${UKAMA_REPO_APP_PKG}/starterd_latest.tar.gz" \
        --strip-components=1 -C "$tmp"

    cp -rf "$tmp"/lib/*      /ukama/apps/lib
    cp -rf "$tmp"/usr/lib/*  /ukama/apps/lib
    cp "$tmp"/sbin/starter.d /sbin/

    rm -rf "$tmp"
}

copy_x86_64_boot() {
    log_message "Extracting boot files from Alpine ISO"

    local ver="${VERSION#v}"
    local iso_url="${MIRROR}/${VERSION}/releases/x86_64"
    iso_url+="/alpine-standard-${ver}.0-x86_64.iso"
    local tmpdir mnt
    tmpdir=$(mktemp -d)
    mnt="$tmpdir/mnt"

    mkdir -p "$mnt" /boot /boot/efi
    trap 'umount "$mnt" 2>/dev/null; rm -rf "$tmpdir"' EXIT

    log_message "Downloading ISO: $iso_url"
    curl -fsSL "$iso_url" -o "$tmpdir/alpine.iso"

    log_message "Mounting ISO"
    mount -o loop "$tmpdir/alpine.iso" "$mnt"

    log_message "Copying kernel, initramfs, and bootloader"
    cp -a "$mnt/boot/." /boot/
    cp -a "$mnt/efi/."  /boot/efi/

    log_message "Unmounting ISO"
    umount "$mnt"
    trap - EXIT

    log_message "Boot files extracted to /boot and /boot/efi"
}

copy_x86_64_kernel() {
    log_message "Installing linux-lts kernel and modules"

    # Update the APK index and install the package
    apk update
    apk add --no-cache linux-lts

    log_message "SUCCESS: linux-lts package and modules installed"
}

copy_misc_files() {
	log "INFO" "Copying various files to image"

    # install the starter.d app
    install_starter_app "/"

    # update /etc/services to add ports
    log "INFO" "Adding all the apps to /etc/services"
    cp "${UKAMA_ROOT}/nodes/ukamaOS/distro/scripts/files/services" \
       "/etc/services"

    # copy mocksysfs related files (not needed for actual HW) - XXX
    mkdir -p "/tmp/sys"
    cp -rf "$UKAMA_ROOT"/builder/scripts/build-system/mocksysfs/* \
       "/tmp/sys/"
    cp -rf "${UKAMA_ROOT}/nodes/ukamaOS/distro/system/noded/mfgdata" \
       "/ukama/mocksysfs/"
}

# Function to create and register a custom OpenRC service
setup_openrc_service() {
    log_message "Creating OpenRC service: $SERVICE_NAME"

    # Ensure init.d directory exists
    mkdir -p /etc/init.d

    # Write the service script
    cat <<SERVICE > /etc/init.d/$SERVICE_NAME
#!/sbin/openrc-run

description="OpenRC Service: $SERVICE_NAME"
command="$SERVICE_CMD"
command_args="$SERVICE_ARGS"

depend() {
    need net
}

start() {
    ebegin "Starting $SERVICE_NAME"
    start-stop-daemon --start --background \\
        --exec "$SERVICE_CMD" -- $SERVICE_ARGS
    eend $?
}

stop() {
    ebegin "Stopping $SERVICE_NAME"
    start-stop-daemon --stop --exec "$SERVICE_CMD"
    eend $?
}
SERVICE

    # Make it executable and add to default runlevel
    chmod +x /etc/init.d/$SERVICE_NAME
    rc-update add $SERVICE_NAME default

    log_message "OpenRC service $SERVICE_NAME enabled"
}

setup_rootfs() {
    log_message "Setting up root filesystem"

    cat > /etc/resolv.conf <<EOF
nameserver 8.8.8.8
EOF
    cat > /etc/apk/repositories <<EOF
https://dl-cdn.alpinelinux.org/alpine/${VERSION}/main
https://dl-cdn.alpinelinux.org/alpine/${VERSION}/community
EOF

    COMMON_DEV_PACKAGES="alpine-base bash sudo shadow tzdata openrc
            eudev eudev-openrc
            kmod dosfstools
            acpid dhcpcd iproute2 iputils
            openssh
            readline autoconf automake cmake
            alpine-sdk build-base libtool
            openssl-dev gnutls-dev curl curl-dev
            libarchive
            sqlite-dev zlib libuuid libcap libidn2 libmicrohttpd-dev
            protobuf e2fsprogs util-linux rsync jansson zstd zstd-dev tree
            git tcpdump ethtool iperf3 htop vim doas
            kbd bison flex"

    ARM_PACKAGES="dtc coreutils i2c-tools"

    # Install base
    apk update && apk upgrade
    apk add --no-cache $COMMON_DEV_PACKAGES

    # Conditionally install extras
    if [[ "$ARCH" == "armv7" || "$ARCH" == "armv7l" ]]; then
        apk add --no-cache $ARM_PACKAGES
    fi

    cat > /etc/dhcpcd.conf <<'EOF'
interface eth0
static ip_address=10.102.81.10/24
static routers=10.102.81.1
static domain_name_servers=8.8.8.8 8.8.4.4
EOF

    # sysinit: early, before any daemons
    rc-update add devfs           sysinit    # mounts /dev,/proc,/sys
    rc-update add modules         sysinit
    rc-update add loadkmap        sysinit    # apply your US keymap
    rc-update add udev-trigger    sysinit    # now sees the USB HID devices
    rc-update add udev-settle     sysinit
    rc-update add udev            boot

    # boot: filesystem mounts, hostname, syslog
    rc-update add sysctl          boot
    rc-update add bootmisc        boot
    rc-update add hostname        boot
    rc-update add syslog          boot

    # default: network, console, SSH
    rc-update add dhcpcd          default
    rc-update add sshd            default
    rc-update add acpid           default

    # vfat support
    mkdir -p /etc/modules-load.d
    cat > /etc/modules-load.d/vfat.conf <<EOF
vfat
fat
EOF

    # USB keyboard
    cat > /etc/modules-load.d/keyboard.conf <<EOF
usbcore
ehci_hcd
xhci_hcd
usbhid
hid_generic
EOF

    ln -sf /usr/share/zoneinfo/UTC /etc/localtime
    echo "ukama-linux" > /etc/hostname

    if ! id ukama >/dev/null 2>&1; then
        adduser -D -s /bin/bash -G wheel ukama
    fi
    if [ "$ARCH" = x86_64 ]; then
        # Retain the original access settings for legacy virtual images.
        echo "root:root" | chpasswd
        echo "ukama:ukama" | chpasswd
        echo "%wheel ALL=(ALL) NOPASSWD: ALL" > /etc/sudoers.d/wheel
        echo "permit persist ukama as root" > /etc/doas.d/doas.conf
        chmod 600 /etc/doas.d/doas.conf
    fi

    log_message "INFO" "Root filesystem setup completed."
}

setup_ukama_dirs() {
    log "INFO" "Creating Ukama directories..."

    mkdir -p "/ukama/configs"
    mkdir -p "/ukama/apps/lib"
    mkdir -p "/ukama/apps/pkgs"
    mkdir -p "/ukama/apps/rootfs"
    mkdir -p "/ukama/apps/registry"
    mkdir -p "/ukama/mocksysfs"
    mkdir -p "/ukama/logs"
    mkdir -p "/ukama/state/starterd/log-spool"

    if [ "$ARCH" = x86_64 ]; then
        echo "$NODE_ID" > /ukama/nodeid
    fi
    echo "localhost"  > "/ukama/bootstrap"

    log "SUCCESS" "Ukama directories created."
}

setup_arm_services() {
    local board=$1
    local system=$UKAMA_ROOT/nodes/ukamaOS/distro/system
    local scripts=$UKAMA_ROOT/builder/scripts/build-system

    apk add --no-cache ca-certificates linux-headers libarchive-dev \
        jansson-dev zlib-dev
    bash "$scripts/build-recovery.sh" "$board" "$system" ""

    # The RAM filesystem and DATA are already mounted by the initramfs.
    # Avoid making local supervision wait on DHCP or backend reachability.
    cat >/etc/init.d/starterd <<'SERVICE'
#!/sbin/openrc-run

description="Ukama application supervisor"
command="/sbin/starter.d"
command_background=yes
pidfile="/run/starterd.pid"
export STARTERD_RECOVERY_DIR=/ukama/data/recovery
export LIFECYCLED_BOOT_ID_FILE=/run/ukama/boot-id

depend() {
    want healthd
    after localmount healthd ukama-sysfs
}

start_pre() {
    checkpath -d -m 0755 /run/ukama || return 1
    cat /proc/sys/kernel/random/boot_id > "$LIFECYCLED_BOOT_ID_FILE"
}
SERVICE
    chmod 0755 /etc/init.d/starterd
    rc-update add starterd default
}

# Main
log "INFO" "Script ${0} called with args $#"

index=0
for arg in "$@"; do
  log "INFO" "arg[${index}]: ${arg}"
  index=$((index + 1))
done

# Parse options using getopts
while getopts "r:n:c:a:A:V:M:" opt; do
    case "${opt}" in
        n) SERVICE_NAME="${OPTARG}" ;;
        c) SERVICE_CMD="${OPTARG}" ;;
        a) SERVICE_ARGS="${OPTARG}" ;;
        A) ARCH="${OPTARG}" ;;
        V) VERSION="${OPTARG}" ;;
        M) MIRROR="${OPTARG}" ;;
        *) usage ;;
    esac
done

setup_rootfs
setup_ukama_dirs
copy_misc_files

case "${ARCH}" in
    aarch64)
        setup_arm_services cnode
        ;;
    x86_64)
        setup_openrc_service
        copy_x86_64_boot
        copy_x86_64_kernel
        ;;
    armv7|armv7l)
        # Firmware is built once, by build-amplifier-image.sh.
        setup_arm_services anode
        ;;
    *)
        echo "Unsupported architecture: ${ARCH}"
        exit 1
        ;;
esac

echo "Rootfs build success."
exit 0
