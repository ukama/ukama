#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Capture GET /v1/status once a second without opening the serial device.
set -euo pipefail
export LC_ALL=C
umask 077

baseUrl=${1:-}
count=${2:-90}
out=""
file=""
stamp=""
row=""
ok=0
i=0
column=0
columns=(sample utc api comm_ok timestamp_ms pv_W mppt_V mppt_A state error
         link_state last_good_age_ms reconnects notifications_dropped
         notifications_failed)

fail() {
    printf '%s\n' "$1" >&2
    exit 2
}

if [[ $# -lt 1 || $# -gt 2 ||
      ! "$baseUrl" =~ ^https?://[a-zA-Z0-9.-]+:[0-9]+(/v1)?/?$ ]]; then
    fail "Usage: $0 http://HOST:PORT[/v1] [samples]"
fi
if [[ ! "$count" =~ ^[1-9][0-9]{0,4}$ ]]; then
    fail "Invalid number of samples"
fi
for cmd in curl jq mktemp; do
    if ! command -v "$cmd" >/dev/null; then
        fail "Missing $cmd"
    fi
done

baseUrl=${baseUrl%/}
baseUrl=${baseUrl%/v1}/v1
out=$(mktemp -d "./controller-$(date -u +%Y%m%dT%H%M%SZ)-XXXXXX")
printf 'Capture directory  %s\n' "$out"
(
    IFS=$'\t'
    printf '%s\n' "${columns[*]}"
) > "$out/status.tsv"

for ((i=1; i<=count; i++)); do
    file=$(printf '%s/%04d' "$out" "$i")
    stamp=$(date -u +%FT%TZ)
    row="unavailable"

    if curl -q --noproxy '*' -fsS --max-time 3 -o "$file.tmp" \
            "$baseUrl/status" 2>"$file.err"; then
        # Keep genuine zero readings and suppress offline measurements.
        if row=$(jq -sre '
            def num: if type == "number" then . else "NA" end;
            select(length == 1) | .[0] | select(.comm_ok | type == "boolean") |
            ["ok", .comm_ok, (.timestamp_ms | num),
             (if .comm_ok then
                [(.solar.power_w | num), (.battery.voltage_v | num),
                 (.controller.mppt_output_current_a | num),
                 (.charge_state // "NA"), (.error_code | num)]
              else ["NA","NA","NA","NA","NA"] end)[],
             (.diagnostics.link_state // "NA"), (.last_good_age_ms | num),
             (.diagnostics.reconnects | num),
             (.diagnostics.notifications_dropped | num),
             (.diagnostics.notifications_failed | num)] | @tsv
        ' "$file.tmp" 2>>"$file.err"); then
            mv "$file.tmp" "$file.json"
            ok=$((ok + 1))
        else
            row="invalid"
        fi
    fi

    if [[ "$row" == unavailable || "$row" == invalid ]]; then
        for ((column=3; column<${#columns[@]}; column++)); do
            row+=$'\tNA'
        done
    fi
    printf '%d\t%s\t%s\n' "$i" "$stamp" "$row" | tee -a "$out/status.tsv"
    if (( i < count )); then
        sleep 1
    fi
done

printf 'Valid status documents %d/%d. See %s/status.tsv for link health.\n' \
    "$ok" "$count" "$out"
if (( ok == 0 )); then
    exit 1
fi
