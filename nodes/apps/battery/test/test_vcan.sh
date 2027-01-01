#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.


# Run in a disposable Linux network namespace with loopback up.
# Creating a new device is mandatory. Never reuse an existing bus.
set -eu
cd "$(dirname "$0")"
daemon=${1:-./battery-host}
export BATTERY_CAN_IFACE=vcan0 BATTERY_PORT=32950 BATTERY_ENABLE_NOTIFY=false
export BATTERY_LISTEN_ADDR=127.0.0.1 BATTERY_MAX_AGE_MS=3500
export BATTERY_PROFILE=pylontech-lv-v1.2
export no_proxy=127.0.0.1 NO_PROXY=127.0.0.1
api="http://127.0.0.1:$BATTERY_PORT/v1"
txFile=/sys/class/net/vcan0/statistics/tx_packets
pid=""
peer=""
expected=0

cleanup() {
    if [ -n "$peer" ]; then
        kill "$peer" 2>/dev/null || true
        wait "$peer" 2>/dev/null || true
    fi
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    ip link del dev vcan0
}

get() {
    wget -q -T 3 -O - "$api/$1"
}

check() {
    route=$1
    expression=$2
    label=$3
    tries=0
    while [ "$tries" -lt 15 ]; do
        if sample=$(get "$route") && printf '%s\n' "$sample" | jq -e "$expression" >/dev/null; then
            printf 'PASS  %s\n' "$label"
            return 0
        fi
        sleep 0.15
        tries=$((tries + 1))
    done
    printf 'FAIL  %s\n%s\n' "$label" "$sample" >&2
    return 1
}

cycle() {
    ./can_peer --interface vcan0 --scenario "$1" --count 1
    expected=$((expected + 6))
}

ip link add dev vcan0 type vcan
trap cleanup EXIT
trap 'exit 1' INT TERM
ip link set vcan0 up
"$daemon" &
pid=$!
check snapshot '.link_state == "online" and .interface == "vcan0" and
    (.comm_ok | not) and .signals.battery_soc.value == null' "Waiting for the first sample"
cycle normal
check snapshot '.complete and .manufacturer == "PYLON" and .signals.battery_soc.value == 75 and
    .signals.charge_current_limit.value == 20 and .charge_authorized == false' "Live CAN data"
cycle zero
check limits '.signals.charge_current_limit.value == 0 and
    .charge_reason == "zero_charge_limit"' "Zero limit"

./can_peer --interface vcan0 --scenario missing-limits --interval-ms 320 --count 15 &
peer=$!
expected=$((expected + 76))
sleep 3.9
check snapshot '.comm_ok and .signals.battery_soc.value == 75 and
    .signals.charge_current_limit.quality == "stale" and
    .signals.charge_current_limit.value == null' "Silent limits with fresh SOC"
wait "$peer"
peer=""

cycle fault
check alarms 'any(.alarms[]; .type == "high_temperature")' "BMS protection"
cycle normal
check snapshot '.complete and .alarms == []' "Protection cleared"
ip link set vcan0 down
check snapshot '.link_state == "offline" and .signals.battery_soc.value == null' "Link lost"
ip link set vcan0 up
check snapshot '.link_state == "online" and .signals.battery_soc.quality == "unknown"' "Reconnect"
cycle normal
check snapshot '.complete' "New session populated"
cycle unsupported
check snapshot '.profile_mismatch and .signals.charge_current_limit.value == null' "Unknown profile"
kill -TERM "$pid"
wait "$pid"
pid=""
test "$(cat "$txFile")" = "$expected"
echo "PASS  All $expected CAN transmissions came from the emulator"
