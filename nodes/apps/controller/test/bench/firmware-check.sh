#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Read controller.d only. Omit the charger serial from shared bench logs.
set -euo pipefail

baseUrl=${1:-}

if [[ $# != 1 || ! "$baseUrl" =~ ^https?://[a-zA-Z0-9.-]+:[0-9]+(/v1)?/?$ ]]; then
    printf 'Usage: %s http://HOST:PORT[/v1]\n' "$0" >&2
    exit 2
fi

baseUrl=${baseUrl%/}
baseUrl=${baseUrl%/v1}
curl -q --noproxy '*' -fsS --max-time 4 "$baseUrl/v1/firmware" |
    jq -e 'select(.source == "VENDOR" and (.job | type == "object")) |
        {identity_fresh, pid, installed_version, target_version, connection_id,
         eligible, reason, busy, probe, storage_ready, downloads_enabled,
         transfer_enabled, control_hold, charge_authorized,
         job: (.job | del(.serial))}'
