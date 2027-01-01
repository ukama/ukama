#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# GET only. A reachable daemon can have an offline charger.
set -euo pipefail

baseUrl=${1:-}
body=""

fail() {
    printf 'FAIL  %s\n' "$1" >&2
    exit 1
}

check_get() {
    local resource=$1
    local status=""

    status=$(curl -q --noproxy '*' -sS --max-time 3 -o "$body" \
                  -w '%{http_code}' "$baseUrl/$resource")
    if [[ "$status" != 200 || ! -s "$body" ]]; then
        fail "GET /$resource returned HTTP $status or an empty response"
    fi
    printf 'PASS  GET /%s\n' "$resource"
}

if [[ $# != 1 || ! "$baseUrl" =~ ^https?://[a-zA-Z0-9.-]+:[0-9]+(/v1)?/?$ ]]; then
    fail "Usage: $0 http://HOST:PORT[/v1]"
fi

baseUrl=${baseUrl%/}
baseUrl=${baseUrl%/v1}/v1
body=$(mktemp)
trap 'rm -f -- "$body"' EXIT

check_get ping
check_get version
check_get status

if ! jq -e '
    (.comm_ok | type == "boolean") and
    has("charge_state") and has("charge_state_raw") and
    has("last_attempt_ms") and has("last_frame_ms") and
    has("last_good_age_ms") and
    (.last_good_age_ms == null or
        (.last_good_age_ms | type == "number" and . >= 0)) and
    (.solar | has("power_w")) and
    (.battery | has("voltage_v") and has("current_a")) and
    (.controller | has("mppt_output_current_a")) and
    .battery.current_a == .controller.mppt_output_current_a and
    (.diagnostics | has("link_state") and has("serial_port") and
        has("notifications_dropped") and has("notifications_failed")) and
    .comm_ok == (.diagnostics.link_state == "online")
' "$body" >/dev/null; then
    fail "Invalid status or link diagnostics"
fi
jq -r '"PASS  Status fields, link \(.diagnostics.link_state)"' "$body"

check_get metrics

# A sparse frame can omit individual readings. Failed links publish none.
if ! jq -e '
    (.comm_ok | type == "boolean") and
    (.metrics | type == "array") and
    (.comm_ok or (.metrics | length == 0)) and
    all(.metrics[];
        .name != "battery_current" and .quality == "valid" and
        (.value | type == "number") and
        (.observed_ms | type == "number" and . > 0) and
        (.age_ms | type == "number" and . >= 0) and
        (.max_age_ms | type == "number") and .age_ms < .max_age_ms) and
    (if any(.metrics[]; .name == "solar_panel_power" and .value == 0)
     then all(.metrics[]; .name != "mppt_efficiency")
     else true end)
' "$body" >/dev/null; then
    fail "Invalid or stale metrics"
fi
echo "PASS  Metrics fields"

check_get alarms
if ! jq -e '(.active | type == "array") and (.history | type == "array")' \
        "$body" >/dev/null; then
    fail "Invalid alarm lists"
fi
