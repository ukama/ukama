#!/bin/bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -euo pipefail
shopt -s nullglob

LAB="$(cd "$(dirname "$0")/.." && pwd)"
CASES="$LAB/scenarios/resilience/recovery"
RUNS="${1:-runs}"
declare -A RESULTS=()
FAILED=0
PASSED=0

if [ "$RUNS" = --help ] || [ "$RUNS" = -h ]; then
    echo "Usage: recovery-report.sh [runs-dir]"
    echo "Use one hardware batch. Every attempt and cleanup must pass."
    exit 0
fi
if [ "$#" -gt 1 ] || [ ! -d "$RUNS" ]; then
    echo "Usage: recovery-report.sh [runs-dir]" >&2
    exit 2
fi

# A skipped check or suppressed cleanup error can still leave passed=true.
result() {
    jq -rs '
        if length == 1 then .[0] else error("expected one report") end |
        select(.suite == "recovery") |
        (.scenario | split("-")[1:] | join("-")) as $target |
        [.scenario,
         if .outcome == "SKIP" or any(.results[]; .state == "SKIP")
         then "SKIP"
         elif .cleanup != "ok" then "CLEANUP"
         elif .passed == true and .outcome == "PASS" and .final_rc == 0
            and all(.results[]; .state == "PASS")
            and any(.results[]; .kind == "event" and
                .name == "board_recovery" and .phase == $target)
            and ([.results[] | select(.kind == "check")] | length >= 3)
         then "PASS" else "FAIL" end] | @tsv
    ' "$1"
}

evidence() {
    local run=$1
    local target=${2#*-}
    local board=""
    local dirs=("$run/$target"-uk-*.??????)
    local dir=""

    [ "${#dirs[@]}" = 1 ] || return 1
    dir=${dirs[0]}
    case "${2%%-*}" in
        tower) board=com ;;
        controller) board=cnode ;;
        amplifier) board=anode ;;
    esac
    jq -es --arg board "$board" --arg target "$target" '
        . as [$pre, $before, $restore, $after] |
        length == 4 and $pre.event == "capabilities" and
        $pre.target == $target and $restore.target == $target and
        $restore.event == "restore" and $restore.clean == true and
        ($pre.nodeId | startswith("uk-")) and $restore.nodeId == $pre.nodeId and
        ($pre.recoverySha256 | test("^[a-f0-9]{64}$")) and
        $pre.recoverySha256 == $restore.recoverySha256 and
        ($before.factory | test("^[a-f0-9]{64}$")) and
        $before.factory == $after.factory and
        all([$before, $after][];
            .identity == $pre.nodeId and .device == $board and
            .mode == "confirmed" and .tries == "2" and .root == "A")
    ' "$dir/1-capabilities.json" "$dir/2-baseline.json" \
        "$dir"/*-restore.json "$dir"/*-cleanup.json >/dev/null
}

for report in "$RUNS"/*/report.json; do
    if ! row=$(result "$report"); then
        echo "Invalid report $report" >&2
        FAILED=1
        continue
    fi
    [ -n "$row" ] || continue
    read -r name state <<< "$row"
    [[ $name =~ ^[a-z-]+$ && -f $CASES/$name.yaml ]] || continue
    if [ "$state" = PASS ] && ! evidence "${report%/*}" "$name"; then
        state=EVIDENCE
    fi
    if [ "$state" != PASS ]; then
        echo "$state $report" >&2
        FAILED=1
    elif [ -n "${RESULTS[$name]:-}" ]; then
        continue
    fi
    RESULTS[$name]=$state
done

printf '%-20s %-11s %-11s %-11s\n' TARGET COM CNODE ANODE
for file in "$CASES"/tower-*.yaml; do
    target=${file##*/tower-}
    target=${target%.yaml}
    printf '%-20s' "$target"
    for role in tower controller amplifier; do
        state=${RESULTS[$role-$target]:-MISSING}
        printf ' %-11s' "$state"
        if [ "$state" = PASS ]; then
            PASSED=$((PASSED + 1))
        fi
    done
    echo
done
echo "$PASSED/27 hardware scenarios passed"
if [ "$PASSED" != 27 ] || [ "$FAILED" != 0 ]; then
    echo "Hardware recovery batch incomplete or failed" >&2
    exit 1
fi
