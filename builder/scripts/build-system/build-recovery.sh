#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Run in the target build environment. Never reuse host or app objects.
set -euo pipefail

board=$1
src=$2
uuid=$3
work=$(mktemp -d)
rescue=/usr/share/ukama/rescue
device=/dev/mmcblk0p2
options=(BOARD="$board" MODE=active UKAMA_CONFIG=/dev/null)

trap 'rm -rf -- "$work"' EXIT

case "$board" in
    com)
        device=/dev/disk/by-partuuid/554b414d-02
        [ -n "$uuid" ]
        ;;
    cnode|anode)
        [ -z "$uuid" ]
        ;;
    *)
        echo "Unknown board $board" >&2
        exit 1
        ;;
esac

# Both init systems use the service templates from the node checkout.
for component in bootctl healthd recovery; do
    mkdir "$work/$component"
    cp -R "$src/$component"/{Makefile,inc,src} "$work/$component/"
done
for component in healthd recovery; do
    cp -R "$src/$component/service" "$work/$component/"
done
mkdir -p "$work/starterd/src"
cp -R "$src/starterd/inc" "$work/starterd/"
cp "$src/starterd/src"/{app_unpack,backend}.c "$work/starterd/src/"
cp "$src/../platform/sys/inc/usys_services.h" "$work/starterd/inc/"

cd "$work"
make -C bootctl "${options[@]}" bootctl
install -D -m 0755 bootctl/bootctl /usr/sbin/bootctl
make -C healthd "${options[@]}" ROOTFS=A DESTDIR=/ install-service
make -C healthd "${options[@]}" ROOTFS=B DESTDIR="$rescue" install-service
make -C recovery "${options[@]}" A_DEVICE="$device" A_UUID="$uuid" \
    NODE_ID_FILE=/ukama/data/identity/nodeid DESTDIR="$rescue" \
    install-service

if [ "$board" != com ]; then
    # The initramfs keeps the watchdog alive until OpenRC is ready.
    for file in /etc/init.d/healthd "$rescue/etc/init.d/healthd"; do
        sed -i '/^    return 0$/i\
    if [ -f /run/watchdog-takeover ]; then\
        sh /run/watchdog-takeover || return 1\
    fi' "$file"
        grep -q 'sh /run/watchdog-takeover' "$file"
    done
fi
