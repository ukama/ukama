#!/bin/bash

# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# The jq filters receive their variables from wait_for.
# shellcheck disable=SC2016
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK=""
STARTER=""
PID=""
ID=""
TAG=""
PORT=34961
APP_PORT=34963
API="http://127.0.0.1:$PORT/v1"

usage() {
    cat <<'USAGE'
Usage: check-starter-update.sh /path/to/starter.d

Run a host-built Starter against three local packages in private Linux
namespaces. The lab acts as the lifecycle gate and backend peer.
Requires bash, cc, curl, jq, tar, sha256sum, util-linux and ip or BusyBox.
USAGE
}

die() {
    printf 'FAIL  %s %s\n' "$ID" "$*" >&2
    if [ -s reply ]; then
        cat reply >&2
        echo >&2
    fi
    exit 1
}

prepare() {
    local version=""

    mkdir apps pkgs state spool
    cc -Wall -Wextra "$SCRIPT_DIR/../tests/runner/starter-probe.c" -o probe
    for version in 1.0 2.0 3.0; do
        echo "$version" >VERSION
        tar -czf "pkgs/labprobe_$version.tar.gz" VERSION probe
    done

    cat >manifest.json <<JSON
{
  "spaces": [{
    "name": "boot",
    "apps": [{
      "name": "labprobe",
      "tag": "1.0",
      "cmd": "probe",
      "argv": ["probe", "$APP_PORT"],
      "port": $APP_PORT,
      "readiness": "yes",
      "health": {"intervalSec": 1, "recoveryMode": "afterUpdate"},
      "update": {"trialSec": 8, "observeSec": 5, "requireBackend": true}
    }]
  }]
}
JSON
}

get() {
    curl -q -fs --noproxy '*' --max-time 2 "$API/$1" -o reply
}

post() {
    local code=""

    code="$(curl -q -sS --noproxy '*' --max-time 4 -o reply \
        -w '%{http_code}' -H 'Content-Type: application/json' \
        --data-binary "@$2" "$API/$1")"
    [ "$code" = "$3" ] || die "POST $1 returned $code, expected $3"
}

wait_for() {
    local end=$((SECONDS + 25))

    while [ "$SECONDS" -lt "$end" ]; do
        kill -0 "$PID" 2>/dev/null || die "Starter exited"
        if get "$1" && jq -e --arg id "$ID" --arg tag "$TAG" \
                "$2" reply >/dev/null; then
            return
        fi
        sleep 0.2
    done
    die "timeout waiting for $1 $2"
}

start() {
    env -i PATH="$PATH" LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}" \
        STARTERD_MANIFEST="$PWD/manifest.json" \
        STARTERD_APPS_ROOT="$PWD/apps" STARTERD_PKGS_DIR="$PWD/pkgs" \
        STARTERD_STATE_DIR="$PWD/state" STARTERD_LOG_SPOOL_DIR="$PWD/spool" \
        STARTERD_RLOG_SOCKET="$PWD/log.sock" STARTERD_READY_FILE="$PWD/ready" \
        STARTERD_HTTP_PORT="$PORT" STARTERD_LIFECYCLE_PORT="$APP_PORT" \
        STARTERD_WIMC_PORT=34962 STARTERD_READY_POLL_SEC=1 \
        STARTERD_PING_TIMEOUT_SEC=1 STARTERD_TERM_GRACE_SEC=1 \
        "$STARTER" &
    PID=$!
    wait_for status '.starterd.bootCompleted and
        .starterd.readiness.state == "ready"'
}

reset() {
    kill -KILL "$PID"
    wait "$PID" 2>/dev/null || true
    start
}

running() {
    local version=""

    wait_for status '.starterd.recoveryRequired == false and
        .spaces[0].apps[0].state == "running"'
    jq -e --arg v "$1" '.spaces[0].apps[0] |
        .tag == $v and .lastGoodTag == $v' reply >/dev/null ||
        die "wrong active release"
    version="$(curl -q -fsS --noproxy '*' --max-time 2 \
        "http://127.0.0.1:$APP_PORT/v1/version")"
    [ "$version" = "$1" ] || die "probe is running $version, expected $1"
}

submit() {
    local sha=""

    ID="$1"
    TAG="$2"
    sha="$(sha256sum "pkgs/labprobe_$TAG.tar.gz")"
    sha="${sha%% *}"
    if [ "$ID" = digest ]; then
        printf -v sha '%064d' 0
    fi
    jq -n --arg id "$ID" --arg tag "$TAG" --arg sha "$sha" '
        {name:"labprobe", tag:$tag, operationId:$id, sha256:$sha}
    ' >command.json
    post update command.json 202
    jq -e --arg id "$ID" '.operationId == $id and
        .result == "pending"' reply >/dev/null || die "bad receipt"
}

trial() {
    submit "$1" "$2"
    wait_for status '.starterd.update | .operationId == $id and
        .result == "pending" and (.nonce | length) > 0'
    jq '.starterd.update | {operationId,challenge:.nonce}' reply >confirm
}

result() {
    wait_for "update/$ID" '.operationId == $id and .requestedTag == $tag and
        .result != "pending"'
    jq -e --arg phase "$1" --arg reason "$2" --arg tag "$3" '
        .phase == $phase and .reason == $reason and .reportPending and
        .committedTag == $tag and
        (if $phase == "completed" then
            .committed and .result == "success" and .attempts == 0
         else
            .committed == false and .result == "failed" and
            ($phase != "rolledBack" or .attempts == 1)
         end)' reply >/dev/null || die "unexpected result"
}

ack() {
    wait_for status '.starterd.update | .operationId == $id and
        .requestedTag == $tag and .reportPending and .result != "pending"'
    jq -n --arg id "$ID" '{operationId:$id}' >ack.json
    post results/ack ack.json 200
    wait_for "update/$ID" '.reportPending == false'
}

check_rejection() {
    submit digest 2.0
    result failed invalid-package 1.0
    running 1.0
    ack
    echo "PASS  Bad digest leaves 1.0 running"

    trial offline 2.0
    jq '.challenge = "stale"' confirm >stale
    post update stale 403
    result rolledBack trial-timeout 1.0
    running 1.0
    ack
    echo "PASS  Unconfirmed trial rolls back without requesting B"

    trial interrupted 2.0
    reset
    result rolledBack interrupted-trial 1.0
    running 1.0
    ack
    echo "PASS  Interrupted trial returns to the previous release"
}

check_commit() {
    trial upgrade 2.0
    post update command.json 200
    jq '.tag = "3.0"' command.json >conflict
    post update conflict 409
    post update confirm 200
    result completed "" 2.0
    running 2.0
    reset
    result completed "" 2.0
    echo '{"operationId":"unrelated"}' >unrelated
    post results/ack unrelated 400
    ack
    reset
    post update command.json 200
    jq -e '.phase == "completed" and .reportPending == false' \
        reply >/dev/null || die "acknowledged result was reopened"
    running 2.0
    echo "PASS  Retry succeeds, replay and acknowledgement survive restart"
}

check_crash() {
    local process=""

    trial "$1" 3.0
    post update confirm 200
    wait_for "update/$ID" '.phase == "observing"'
    wait_for status '.spaces[0].apps[0] | .tag == "3.0" and .pid > 1'
    process="$(jq -r '.spaces[0].apps[0].pid' reply)"
    if [ "$1" = missing ]; then
        rm apps/boot/labprobe/2.0/probe
    fi
    kill -KILL "$process"
}

run_checks() {
    STARTER="$1"
    [ "$$" = 1 ] || die "private PID namespace required"
    if ! ip link set lo up 2>/dev/null; then
        busybox ifconfig lo up
    fi

    # Keep bootctl away from the host's board configuration and DATA.
    echo ukama.board=lab >cmdline
    mount --bind "$PWD/cmdline" /proc/cmdline
    start
    running 1.0
    check_rejection
    check_commit

    check_crash late
    result rolledBack process-exited 2.0
    running 2.0
    ack
    echo "PASS  Crash during observation restores 2.0"

    check_crash missing
    result rollbackFailed previous-release-missing 2.0
    wait_for status '.starterd.recoveryRequired and
        .starterd.recoveryReason == "app:boot:labprobe"'
    echo "PASS  Missing rollback release triggers a recovery request"
}

main() {
    local binary=""
    local script="$SCRIPT_DIR/check-starter-update.sh"

    if [ "${1:-}" = --help ] || [ "${1:-}" = -h ]; then
        usage
        return
    fi
    if [ "$#" -ne 1 ] || [ ! -f "$1" ] || [ ! -x "$1" ]; then
        usage >&2
        exit 2
    fi

    binary="$(realpath "$1")"
    umask 077
    WORK="$(mktemp -d "${TMPDIR:-/tmp}/ukama-update.XXXXXXXX")"
    trap 'rm -rf -- "$WORK"' EXIT
    (
        cd "$WORK"
        prepare
        unshare --user --map-root-user --mount --propagation private \
            --net --pid --fork --kill-child --mount-proc \
            bash -s -- "$script" "$binary" <<'CHECK'
source "$1"
run_checks "$2"
CHECK
    )
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    main "$@"
fi
