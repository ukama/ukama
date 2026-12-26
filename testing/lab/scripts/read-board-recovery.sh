#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Run through the lab console on A or B. Never select or confirm a root.
# shellcheck shell=dash
set -efu
export LC_ALL=C
# Prefer the installed Ukama bootctl over systemd's tool of the same name.
export PATH="/usr/sbin:/sbin:$PATH"
DATA=/ukama/data
FACTORY=$DATA/factory

# Identify the mounted device by major:minor. /dev/root may be an alias.
volume() {
    local mount_id="$1"
    local expected="$2"
    local device=""

    device=$(sed -n 's/^DEVNAME=//p' "/sys/dev/block/$mount_id/uevent")
    [ -n "$device" ] || return 1
    blkid "/dev/$device" | grep -Fq " LABEL=\"$expected\""
}

mount_record() {
    awk -v path="$1" '
        $5 == path && $4 == "/" {
            for (i=7; i<NF; i++) {
                if ($i == "-") {
                    if (++count != 1) exit 1
                    print $3, $(i+1), $6
                }
            }
        }
    ' /proc/self/mountinfo
}

mounted_root() {
    local record=""

    record=$(mount_record /) || return 1
    # Fixed fields from mountinfo, with globbing disabled.
    # shellcheck disable=SC2086
    set -- $record
    [ "$#" = 3 ] || return 1
    case "$2" in
        ext4)
            volume "$1" UKAMA_A || return 1
            echo A
            ;;
        squashfs)
            case ",$3," in
                *,ro,*) echo B ;;
                *) return 1 ;;
            esac
            ;;
        *) return 1 ;;
    esac
}

# Exclude volatile mock sensor values. Compare each stamped EEPROM,
# its schema and the factory marker, including the FEM band on ANode.
inventory() {
    local path=""
    local entry=""

    cd "$FACTORY" || return 1
    case "$1" in
        com)
            set -- schema/com.json schema/trx.json schema/mask.json \
                flash-attempt i2c-0/0-0050 i2c-1/1-0050 i2c-1/1-0051
            ;;
        cnode)
            set -- schema/cnode.json flash-attempt i2c-0/0-0050
            ;;
        anode)
            case "$(cat fem-band)" in
                B1|B41|B48) ;;
                *) return 1 ;;
            esac
            set -- schema/ctrl.json schema/fe1.json schema/fe2.json \
                fem-band i2c-0/0-0051 i2c-1/1-0050 i2c-2/2-0050
            ;;
        *) return 1 ;;
    esac
    for entry do
        case "$entry" in
            i2c-*) path="sys/bus/i2c/devices/$entry/eeprom" ;;
            *) path=$entry ;;
        esac
        [ -s "$path" ] && [ ! -L "$path" ] || return 1
        sha256sum "$path" || return 1
    done
}

process_id() {
    local file=""
    local name=""
    local pid=""
    local rest=""

    set +f
    for file in /proc/[0-9]*/stat; do
        set -f
        read -r pid name rest < "$file" 2>/dev/null || continue
        if [ "$name" = "($1)" ]; then
            # PID and kernel start ticks distinguish a restarted process.
            # shellcheck disable=SC2086
            set -- $rest
            [ "$1" != Z ] || return 1
            echo "$pid-${20}"
            return 0
        fi
    done
    return 1
}

read_data() {
    local record=""
    local files=""
    local sum=""

    record=$(mount_record "$DATA")
    if [ -z "$record" ]; then
        echo 'data=missing'
        return
    fi
    # shellcheck disable=SC2086
    set -- $record
    [ "$#" = 3 ] && [ "$2" = ext4 ] || return 1
    volume "$1" UKAMA_DATA
    echo 'data=mounted'
    echo "identity=$(cat "$DATA/identity/nodeid")"
    cmp -s /ukama/nodeid "$DATA/identity/nodeid"
    files=$(inventory "$BOARD")
    sum=$(printf '%s\n' "$files" | sha256sum)
    echo "factory=${sum%% *}"
    if [ "$ROOT" = A ]; then
        [ /ukama/mocksysfs/sys -ef "$FACTORY/sys" ]
        [ /ukama/mocksysfs/mfgdata/schema -ef "$FACTORY/schema" ]
    fi
}

[ "$#" = 2 ] || exit 2
BOARD=$(cat /etc/ukama/board)
ROOT=$(mounted_root)
KERNEL=$(cat /proc/sys/kernel/random/boot_id)
echo "token=$1"
echo "device=$BOARD"
echo "root=$ROOT"
echo "kernel=$KERNEL"
echo "image=$(cat /etc/ukama/release-id)"
echo "health=$(process_id healthd || true)"
echo "starter=$(process_id starter.d || true)"
echo "agent=$(process_id recovery || true)"
read_data
if STATE=$(bootctl status); then
    printf '%s\n' "$STATE"
    if printf '%s\n' "$STATE" | grep -qx 'mode=confirmed'; then
        [ /tmp/sys -ef "$FACTORY/sys" ]
        [ -s /tmp/sys/inventory_db ]
    fi
    ID=$(printf '%s\n' "$STATE" | sed -n 's/^repair=//p')
    case "$ID" in
        ''|*[!0-9]*) exit 1 ;;
    esac
    FILE="$DATA/recovery/repair-$ID.json"
    if [ "$ID" != 0 ] && [ -f "$FILE" ]; then
        printf 'receipt='
        tr -d '\n' < "$FILE"
        echo
    fi
else
    echo 'mode=unavailable'
fi
if [ "$ROOT" = A ] && [ "$2" = confirmed ]; then
    PORT=${STARTERD_HTTP_PORT:-}
    if [ -z "$PORT" ]; then
        PORT=$(awk '$1=="starter"{split($2,a,"/");print a[1];exit}' \
            /etc/services)
    fi
    case "$PORT" in
        ''|*[!0-9]*) exit 1 ;;
    esac
    STATUS=$(curl -fsS --max-time 3 "http://127.0.0.1:$PORT/v1/status")
    printf 'status='
    printf '%s' "$STATUS" | tr -d '\n'
    echo
fi
if [ "$ROOT" = A ] && [ "$2" = stable ]; then
    printf "operations="
    tr -d "\n" < /ukama/state/starterd/state.json
    echo
fi
if [ "$ROOT" = B ]; then
    STATUS=$(recovery status)
    echo "recovery=$STATUS"
    if [ "$2" = online ]; then
        [ -s /run/ukama/org ] && [ -s /run/ukama/ip_file ] || exit 1
        MESH=$(process_id mesh.d)
        echo "mesh=$MESH"
    fi
fi
[ "$KERNEL" = "$(cat /proc/sys/kernel/random/boot_id)" ]
echo "end=$1"
