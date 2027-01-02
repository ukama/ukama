#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Use only with an isolated simulator. For hardware run test_readonly.sh.
set -euo pipefail

baseUrl=${2:-}
testDir=$(dirname "$0")

fail() {
    printf 'FAIL  %s\n' "$1" >&2
    exit 1
}

check_route() {
    local method=$1
    local resource=$2
    local expected=$3
    local body=${4:-}
    local status=""
    local payload=()

    # Check the device that controller.d actually opened before each request.
    if ! curl -q --noproxy '*' -fsS --max-time 3 "$baseUrl/status" |
        jq -se 'length == 1 and .[0].comm_ok == true and
                (.[0].diagnostics.device | test("^/dev/pts/[0-9]+$"))' \
                >/dev/null; then
        fail "Expected controller.d connected to a local simulator PTY"
    fi

    if [[ -n "$body" ]]; then
        payload=(-H 'Content-Type: application/json' -d "$body")
    fi
    status=$(curl -q --noproxy '*' -sS --max-time 3 -X "$method" \
                  "${payload[@]}" \
                  -o /dev/null -w '%{http_code}' "$baseUrl/$resource")
    if [[ "$status" != "$expected" ]]; then
        fail "$method /$resource returned HTTP $status, expected $expected"
    fi
    printf 'PASS  %s /%s returned HTTP %s\n' "$method" "$resource" "$status"
}

if [[ $# != 2 || "$1" != --isolated-simulator ||
      ! "$baseUrl" =~ ^http://127\.0\.0\.1:[0-9]+(/v1)?/?$ ]]; then
    fail "Usage: $0 --isolated-simulator http://127.0.0.1:PORT[/v1]"
fi

baseUrl=${baseUrl%/}
baseUrl=${baseUrl%/v1}/v1
bash "$testDir/test_readonly.sh" "$baseUrl"

check_route GET    nonexistent 404
check_route POST   status      405 '{}'
check_route DELETE metrics     405
check_route PUT    absorption  501 '{"voltage_v":57.6}'
check_route PUT    float       501 '{"voltage_v":55.2}'
check_route POST   relay       501 '{"state":true}'
