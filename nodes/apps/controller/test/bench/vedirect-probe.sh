#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# One supervised HEX Ping through controller.d. No direct serial access.
set -euo pipefail
set +x

baseUrl=${2:-}
tokenFile=${3:-}
token=""
result=""
deadline=0

fail() {

    printf '%s\n' "$1" >&2
    exit 1
}

if [[ $# != 3 || $1 != --supervised ||
      ! "$baseUrl" =~ ^http://127\.0\.0\.1:[0-9]+(/v1)?/?$ ]]; then
    fail "Usage: $0 --supervised http://127.0.0.1:PORT[/v1] TOKEN_FILE"
fi
if [[ ! -f "$tokenFile" || -L "$tokenFile" ]]; then
    fail "Expected a local token file"
fi
token=$(<"$tokenFile")
if [[ ! "$token" =~ ^[0-9a-f]{64}$ ]]; then
    fail "Invalid local token"
fi

baseUrl=${baseUrl%/}
baseUrl=${baseUrl%/v1}/v1/firmware
# Keep the bearer out of the curl argument list and disable user curl config.
printf 'Authorization: Bearer %s\n' "$token" |
    curl -q --noproxy '*' -fsS --max-time 4 -H @- \
         -H 'Content-Type: application/json' -d '{}' "$baseUrl/probe" |
    jq -e '.reason == "accepted"' >/dev/null
unset token

deadline=$((SECONDS + 12))
while (( SECONDS < deadline )); do
    result=$(curl -q --noproxy '*' -fsS --max-time 3 "$baseUrl" | jq -er '.probe')
    if [[ "$result" == passed ]]; then
        printf 'PASS  HEX Ping matched the version and TEXT resumed\n'
        exit 0
    elif [[ "$result" != pending ]]; then
        fail "Probe failed or controller restarted"
    fi
    sleep 0.25
done
fail "No probe result before timeout"
