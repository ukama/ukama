#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Read an existing SocketCAN link. Never set the bitrate or send a frame.
set -euo pipefail
umask 077
export LC_ALL=C

iface=${1:-}
duration=${2:-}
directory=${3:-}
allowVcan=${ALLOW_VCAN:-0}
boardRev=${BOARD_REV:-}
packModel=${PACK_MODEL:-}
packFirmware=${PACK_FIRMWARE:-}
reference=${REFERENCE:-}
started=""
endedUs=0
link=""
pid=""
result=0
status=failed

fail() {
    printf '%s\n' "$1" >&2
    exit 1
}

read_link() {
    ip -j -details link show dev "$iface" | jq -ce --arg name "$iface" '
        .[0] | select(.ifname == $name and (.flags | index("UP"))) |
        {ifindex, link_kind: .linkinfo.info_kind,
         bitrate: (.linkinfo.info_data.bittiming.bitrate // .linkinfo.info_data.bitrate)}'
}

finish() {
    if [[ -n "$pid" ]]; then
        kill -TERM "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    if ! ip -details -statistics link show dev "$iface" > "$directory/link-after.txt"; then
        status=failed
    fi

    jq -n --argjson link "$link" --arg interface "$iface" --arg status "$status" \
        --arg board "$boardRev" --arg model "$packModel" --arg firmware "$packFirmware" \
        --arg reference "$reference" --arg started "$started" --argjson seconds "$duration" \
        --argjson ended "$endedUs" '
        $link + {interface: $interface, board_rev: $board, pack_model: $model,
                 pack_firmware: $firmware, reference: $reference, started_utc: $started,
                 duration_s: $seconds, ended_us: $ended, status: $status}' > "$directory/metadata.json"

    if [[ "$status" == ok ]]; then
        printf 'Capture saved in %s\n' "$directory"
    elif [[ "$status" == failed ]]; then
        fail "Capture failed. Check the link snapshots and candump.err."
    fi
}

if [[ $# != 3 || -z "$directory" || ! "$iface" =~ ^[A-Za-z0-9_][A-Za-z0-9_.-]{0,14}$ ||
      "$iface" == any || ! "$duration" =~ ^[1-9][0-9]{0,3}$ || "$duration" -gt 3600 ]]; then
    fail "Usage: $0 IFACE SECONDS DIRECTORY (1 to 3600 seconds, new directory)"
fi
if [[ -z "$boardRev" || -z "$packModel" || -z "$packFirmware" || -z "$reference" ]]; then
    fail "Set BOARD_REV, PACK_MODEL, PACK_FIRMWARE and REFERENCE (use none for no host)."
fi

if [[ -z "${EPOCHREALTIME:-}" ]]; then
    fail "Capture needs Bash 5 or newer for the end timestamp."
fi
link=$(read_link) || fail "No active interface named $iface."
case "$(jq -r .link_kind <<< "$link")" in
    can)
        ;;
    vcan)
        if [[ "$allowVcan" != 1 ]]; then
            fail "Set ALLOW_VCAN=1 for a virtual bench capture."
        fi
        ;;
    *)
        fail "Expected a CAN interface."
        ;;
esac

started=$(date -u +%Y-%m-%dT%H:%M:%SZ)
mkdir -- "$directory"
trap finish EXIT
trap 'status=interrupted; exit 130' INT TERM HUP
ip -details -statistics link show dev "$iface" > "$directory/link-before.txt"

# An inactivity timeout alone never ends on a busy bus.
timeout -k 2s "${duration}s" candump -L -d "$iface,0:0,#FFFFFFFF" \
    > "$directory/candump.log" 2> "$directory/candump.err" &
pid=$!
wait "$pid" || result=$?
endedUs=${EPOCHREALTIME/./}
pid=""

# Some can-utils versions report socket drops to stdout, others to stderr.
if grep -q DROPCOUNT "$directory/candump.log"; then
    grep DROPCOUNT "$directory/candump.log" >> "$directory/candump.err"
fi
if [[ "$result" != 124 || "$(read_link)" != "$link" ]]; then
    exit 1
elif grep -q DROPCOUNT "$directory/candump.err"; then
    exit 1
elif [[ ! -s "$directory/candump.log" ]]; then
    status=empty
    fail "No CAN frames received. Saved link snapshots for diagnosis."
fi
status=ok
