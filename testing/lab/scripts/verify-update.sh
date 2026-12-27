#!/bin/bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Read the running app version and verify BFF update requests. Only the
# lab's own virtual example process may be faulted. Starter owns rollback.
# The node shell and awk expand their own variables.
# shellcheck disable=SC2016
set -euo pipefail
umask 077

die() {
    echo "verify-update: $*" >&2
    exit 1
}

if [[ ${1:-} == --preflight ]]; then
    for tool in podman timeout jq awk cmp; do
        command -v "$tool" >/dev/null || die "missing $tool"
    done
    exit 0
fi

if [[ ${1:-} == --version ]]; then
    [[ $# == 5 ]] || die "invalid version arguments"
else
    [[ $# == 9 && $5 == example ]] || die "invalid update arguments"
fi
step=$1
node=$2
factory=$3
run=$4
app=$5
starter=${ULAB_STARTER_PORT:-18001}
port=
[[ $node =~ ^[[:alnum:]][[:alnum:]_.-]+$ ]] || die "invalid node"
[[ $app =~ ^[[:alnum:]][[:alnum:]_.-]*$ ]] || die "invalid application"
if [[ $step != --version ]]; then
    tag=$6
    expected=$7
    fault=$8
    limit=$9
    [[ $tag =~ ^[[:alnum:]][[:alnum:]_.+-]*$ ]] || die "invalid release"
    [[ $limit =~ ^[0-9]+$ ]] || die "invalid timeout"
    if (( limit == 0 )); then
        limit=2400
    fi
    out="$run/updates/$node/$tag"
fi
state="$run/runtime-nodes/$node.env"
down=0
stopped=
candidate=
operation=
injected=0

read_key() {
    awk -F= -v key="$2" '$1 == key {print $2}' "$1"
}

inside() {
    timeout -k 2 8 podman exec "$cid" "$@"
}

inspect() {
    timeout -k 2 8 podman inspect -f "$1" "$cid"
}

bind_node() {
    local net name

    [[ $(read_key "$state" LOGICAL_NODE_ID) == "$node" ]] ||
        die "wrong runtime node"
    [[ $(read_key "$state" FACTORY_NODE_ID) == "$factory" ]] ||
        die "wrong factory ID"
    name=$(read_key "$state" CONTAINER_NAME)
    net=$(read_key "$run/runtime-net/net.env" LAB_NET)
    [[ $name =~ ^[[:alnum:]][[:alnum:]_.-]+$ ]] || die "invalid container"
    [[ $net == ukama-lab-* ]] || die "missing private lab network"
    cid=$(timeout 8 podman inspect -f '{{.Id}}' "$name")
    [[ $cid =~ ^[0-9a-f]{64}$ ]] || die "invalid container ID"
    inspect '{{json .NetworkSettings.Networks}}' |
        jq -e --arg net "$net" 'keys == [$net]' >/dev/null ||
        die "not on the selected lab network"
    [[ $(inside cat /ukama/nodeid) == "$factory" ]] || die "node ID changed"
    if [[ $app == example ]]; then
        port=${ULAB_EXAMPLE_PORT:-}
    fi
    if [[ -z $port ]]; then
        port=$(inside awk -v app="$app" '
            $1 == app { split($2, a, "/"); print a[1]; exit }
        ' /etc/services)
    fi
    if [[ $app == example && -z $port ]]; then
        port=18888
    fi
    [[ $port =~ ^[0-9]+$ && $starter =~ ^[0-9]+$ ]] ||
        die "$node $app: missing or invalid port"
}

get() {
    inside curl --noproxy '*' -fsS --max-time 2 "http://127.0.0.1:$1/v1/$2"
}

snapshot() {
    get "$starter" status | jq -e --arg app "$app" '
        [.spaces[].apps[] | select(.name == $app)] as $apps |
        select(($apps | length) == 1 and .starterd.recoveryRequired == false) |
        {starter: .starterd, app: $apps[0]}'
}

current_version() {
    local version active
    local end=$((SECONDS + 30))

    while (( SECONDS < end )); do
        if active=$(snapshot | jq -er '
            select(.starter.updateInProgress == false) |
            .app | select(.state == "running") | .tag | strings
        ') && version=$(get "$port" version); then
            if [[ $version == "$active" && $version != latest &&
                  $version != current &&
                  $version =~ ^[[:alnum:]][[:alnum:]_.+-]*$ ]]; then
                printf '%s\n' "$version"
                return
            fi
        fi
        sleep 1
    done
    die "$node $app: cannot confirm running version" \
        "(tag=${active:-missing}, version=${version:-missing})"
}

ready() {
    jq -e '.starter.bootCompleted and .starter.updateInProgress == false
        and .starter.readiness.state == "ready" and .app.state == "running"
        and .app.pid > 1 and .app.policy.update.enabled' "$1" >/dev/null
}

healthy() {
    local version

    version=$(get "$port" version) || return 1
    [[ $version == "$1" ]] || return 1
    get "$port" ping >/dev/null
}

# Only hashes and operation IDs are needed from the node.
fingerprint() {
    inside sh -ec '
        cat /ukama/nodeid
        sha256sum "${STARTERD_MANIFEST:-/ukama/manifest.json}"
        if test -d /ukama/configs/example; then
            find /ukama/configs/example -type f -exec sha256sum {} \;
        fi
    ' | LC_ALL=C sort
}

records() {
    inside sh -ec '
        file="${STARTERD_STATE_DIR:-/ukama/state/starterd}/state.json"
        if test -f "$file"; then
            cat "$file"
        else
            echo "{\"operations\":{}}"
        fi
    ' | jq -e '.operations | to_entries | map(select(.value.name=="example"))'
}

baseline() {
    local file="$out/before.json" old

    mkdir -p "$run/updates/$node"
    mkdir "$out" || die "duplicate target or stale evidence"
    echo "$cid" >"$out/container"
    printf '%s\tbaseline\n' "$EPOCHSECONDS" >"$out/timeline.tsv"
    inspect '{{.State.StartedAt}}' >"$out/start"
    snapshot >"$file"
    ready "$file" || die "Starter or example is not ready"
    old=$(jq -er .app.tag "$file")
    [[ $old != "$tag" ]] || die "target is already active"
    healthy "$old" || die "baseline version or ping failed"
    if [[ $expected == rolledBack || $fault == backhaul ]]; then
        jq -e '.app.policy.update.rollback' "$file" >/dev/null ||
            die "rollback and observation are disabled"
    fi
    fingerprint >"$out/config"
    records | jq -e '
        select(all(.[]; .value.reportPending == false and
            .value.result != "pending")) | map(.key)' >"$out/known.json" ||
        die "previous result still outstanding"
}

signal_app() {
    inside sh -ec '
        tr "\000" "\n" <"/proc/$1/environ" |
            grep -qx UKAMA_APP_NAME=example
        kill "-$2" "$1"
    ' sh "$candidate" "$1"
}

restore_link() {
    inside ip link set dev eth0 up || return 1
    inside ip -o link show up dev eth0 | grep -q eth0 || return 1
    down=0
}

cleanup() {
    local rc=$?

    trap - EXIT INT TERM HUP
    if (( down )); then
        restore_link || rc=1
    fi
    if [[ -n $stopped ]] && inside test -e "/proc/$stopped"; then
        signal_app CONT || rc=1
    fi
    exit "$rc"
}

inject() {
    case "$fault:$phase" in
        hang:trial)
            stopped=$candidate
            signal_app STOP
            inside sh -ec '
                grep -q "^State:.*T" "/proc/$1/status"
                if curl -fs --max-time 1 "http://127.0.0.1:$2/v1/ping"; then
                    exit 1
                else
                    test "$?" = 28
                fi
            ' sh "$candidate" "$port"
            ;;
        crash:trial|late-crash:observing)
            signal_app KILL
            ;;
        restart-trial:trial)
            # The existing lab host service brings the container back.
            timeout 10 podman kill --signal KILL "$cid" >/dev/null
            ;;
        backhaul:observing)
            healthy "$tag" || die "unhealthy before link loss"
            down=1
            inside ip link set dev eth0 down
            inside ip -o link show dev eth0 | grep -q 'state DOWN'
            ;;
        *) return 0 ;;
    esac
    injected=1
    printf '%s %s %s\n' "$operation" "$phase" "$fault" >"$out/fault"
    printf '%s\t%s\n' "$EPOCHSECONDS" "$fault" >>"$out/timeline.tsv"
}

activation() {
    local pid

    pid=$(jq -er .app.pid "$out/status.json")
    if [[ -z $candidate ]]; then
        [[ $pid -gt 1 && $pid != "$old_pid" ]] || return 0
        jq -e --arg tag "$tag" '.app.tag == $tag and
            .app.update.candidateTag == $tag' "$out/status.json" \
            >/dev/null || return 0
        healthy "$tag" || return 0
        candidate=$pid
        cp "$out/status.json" "$out/activation.json"
    fi
    [[ $candidate == "$pid" ]] || die "candidate instance changed"
    if (( !injected )); then
        inject
    fi
}

verify_result() {
    local reason="" active="$old" pid start

    case "$fault" in
        invalid-package) reason=invalid-package ;;
        crash|late-crash) reason=process-exited ;;
        hang) reason=trial-timeout ;;
        restart-trial) reason=interrupted-trial ;;
    esac
    if [[ $expected == completed ]]; then
        active=$tag
    fi
    jq -e --arg old "$old" --arg tag "$tag" --arg active "$active" \
        --arg phase "$expected" --arg reason "$reason" '
        .phase == $phase and .previousTag == $old and
        .committedTag == $active and .activeTag == $active and
        .reportPending == false and
        (if .phase == "completed" then
            .committed and .result == "success" and
            .candidateTag == $tag and .attempts == 0
        else
            .committed == false and .result == "failed" and
            .reason == $reason and
            (if .phase == "rolledBack" then
                .attempts == 1 and .candidateTag == $tag
            else .attempts == 0 and .candidateTag == "" end)
        end)' "$out/result.json" >/dev/null || die "unexpected result"

    snapshot >"$out/after.json"
    ready "$out/after.json" || die "node not ready after update"
    pid=$(jq -er --arg tag "$active" \
        '.app | select(.tag == $tag) | .pid' "$out/after.json")
    case "$expected" in
        completed) [[ $pid == "$candidate" ]] || die "candidate changed" ;;
        failed) [[ $pid == "$old_pid" ]] || die "baseline restarted" ;;
        rolledBack)
            if [[ $fault != restart-trial && $pid == "$candidate" ]]; then
                die "candidate remains"
            fi
            ;;
    esac
    healthy "$active" || die "final version or ping failed"
    start=$(inspect '{{.State.StartedAt}}')
    if [[ $fault == restart-trial ]]; then
        [[ $start != "$(<"$out/start")" ]] || die "restart not observed"
    else
        [[ $start == "$(<"$out/start")" ]] || die "unexpected node restart"
    fi
    fingerprint >"$out/config.after"
    cmp "$out/config" "$out/config.after" || die "configuration changed"
    records | jq -e --slurpfile old "$out/known.json" --arg id "$operation" \
        'map(.key) - $old[0] == [$id]' >/dev/null ||
        die "expected exactly one new operation"
    printf '%s\tacknowledged\n' "$EPOCHSECONDS" >>"$out/timeline.tsv"
    echo "verify-update: node=$node operation=$operation result=$expected"
}

terminal() {
    [[ $phase == "$expected" ]] || die "unexpected terminal phase $phase"
    if [[ $expected != failed ]]; then
        [[ -n $candidate ]] || die "candidate never observed"
        [[ -z $fault || $injected == 1 ]] || die "missed $fault window"
    fi
    get "$starter" "update/$operation" >"$out/result.json"
    jq -e --arg id "$operation" --arg tag "$tag" --arg phase "$phase" '
        .operationId == $id and .requestedTag == $tag and
        .name == "example" and .phase == $phase and
        (.sha256 | test("^[a-fA-F0-9]{64}$"))' "$out/result.json" \
        >/dev/null || die "operation mismatch"
    if (( down )); then
        jq -e '.reportPending == true' "$out/result.json" >/dev/null ||
            die "missing queued outcome during outage"
        cp "$out/result.json" "$out/pending.json"
        healthy "$tag" || die "local app failed during outage"
        restore_link || die "could not restore lab link"
        return
    fi
    if jq -e '.reportPending == false' "$out/result.json" >/dev/null &&
        ready "$out/status.json"; then
        verify_result
        exit 0
    fi
}

observe() {
    local id phase delay old old_pid last=""

    [[ $(<"$out/container") == "$cid" ]] || die "container replaced"
    old=$(jq -er .app.tag "$out/before.json")
    old_pid=$(jq -er .app.pid "$out/before.json")
    trap cleanup EXIT
    trap 'exit 130' INT TERM HUP
    while (( SECONDS < limit )); do
        delay=0.2
        if ! snapshot >"$out/status.json"; then
            [[ $fault == restart-trial && $injected == 1 ]] ||
                die "Starter unavailable or requested recovery"
            sleep 1
            continue
        fi
        id=$(jq -r '.app.update.operationId // empty' "$out/status.json")
        if [[ -z $operation ]]; then
            if [[ -z $id ]] || jq -e --arg id "$id" \
                'index($id) != null' "$out/known.json" >/dev/null; then
                sleep 0.2
                continue
            fi
            [[ $id =~ ^[[:alnum:]_.:-]+$ && $id != . && $id != .. ]] ||
                die "invalid operation ID"
            operation=$id
            echo "$id" >"$out/operation"
        fi
        [[ $operation == "$id" ]] || die "operation changed"
        phase=$(jq -er --arg tag "$tag" \
            '.app.update | select(.requestedTag == $tag) | .phase' \
            "$out/status.json") || die "wrong release"
        if [[ $last != "$phase" ]]; then
            printf '%s\t%s\n' "$EPOCHSECONDS" "$phase" >>"$out/timeline.tsv"
            last=$phase
        fi
        case "$phase" in
            staging|rollback) ;;
            trial|observing)
                [[ $expected != failed ]] || die "bad package reached trial"
                activation
                if [[ $phase == observing || $injected == 1 ]]; then
                    delay=2
                fi
                ;;
            *) terminal; delay=2 ;;
        esac
        sleep "$delay"
    done
    die "no acknowledged $expected for $node $tag in $limit seconds"
}

bind_node
case "$step" in
    --version) current_version ;;
    before) baseline ;;
    after) observe ;;
    *) die "invalid step" ;;
esac
