#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Read-only checks. The daemon may be online with no pack connected.
set -euo pipefail
base=${1:-}
route=""
if [[ $# != 1 || ! "$base" =~ ^https?://[a-zA-Z0-9.-]+:[0-9]+(/v1)?/?$ ]]; then
    printf 'Usage: %s http://HOST:PORT[/v1]\n' "$0" >&2
    exit 2
fi
base=${base%/}
base=${base%/v1}/v1

get() {
    curl -q --noproxy '*' --max-time 4 -fsS "$base/$1"
}

[[ $(get ping) == OK ]]
[[ -n $(get version) ]]
echo "PASS  Ping and version"
for route in status snapshot metrics limits alarms diagnostics; do
    get "$route" | jq -e --arg route "$route" '
        .schema_version == 1 and .control_available == false and
        .application_tx_enabled == false and
        (if $route == "alarms" then (.alarms|type) == "array"
         elif $route == "diagnostics" then (.diagnostics.frames|type) == "number"
         elif $route == "metrics" then (.metrics|type) == "array"
         else .charge_authorized == false and .discharge_authorized == false and
              (.signals.charge_current_limit | has("quality") and has("value"))
         end)' >/dev/null
    printf 'PASS  GET /v1/%s\n' "$route"
done
