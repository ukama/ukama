#!/bin/bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Keep jq variables inside the filters passed to require().
# shellcheck disable=SC2016
set -euo pipefail
umask 077

PROBE="$(dirname "$0")/read-board-recovery.sh"
ADAPTER=${ULAB_RECOVERY_ADAPTER:-}
ARM=${ULAB_RECOVERY_ARM:-}
DIR=""
BASE=""
STATE=""
RESULT=""
STEP=0
LIMIT=60

usage() {
    cat <<'USAGE'
Usage: check-board-recovery.sh NODE TARGET RUN_DIR SECONDS
       check-board-recovery.sh --preflight NODE TARGET

Set ULAB_RECOVERY_ARM to the physical node ID and ULAB_RECOVERY_ADAPTER
to the absolute path of an executable for the isolated lab bench.

Targets: boot-failed, direct-recovery, good-repair, backend-repair,
bad-repair, watchdog, power-loss, storage-failure, independent-b.

Adapter interface: ADAPTER VERB NODE TARGET TOKEN STEP
Read-only preflight must verify the entire target before any fault.
Each invocation must fail if it misses a transition or loses observation.
Bind measurements to the selected console, including when DATA is absent.
Never switch a shared supply for a board-specific test.

* preflight, trigger and cleanup print a single JSON object containing
  nodeId, target, token and event (the actual STEP observed).
  Preflight requires disposable, reflashVerified and supported true, and
  recoverySha256 for protected B. Power loss requires isolatedPower true.
  Backend repair requires backendSelection true.
* observe waits for STEP, runs stdin on the board as sh -s -- TOKEN STEP and
  returns the probe output unchanged. Capture early boot and pre-reboot
  stages via the console or an instrumented bench. On ANode in B append
  rf=off only after independent measurement. No cached status snapshots.
* trigger applies the named fixture to this board only. Return the actual
  observation, including relevant fields checked below. Do not confirm A,
  retry a failed install or forge a receipt. Power cuts need phase evidence.
* cleanup reverses fixtures, restores a healthy A and returns clean=true
  plus a new recoverySha256 measurement. It must tolerate partial triggers.
  The runner then rechecks A and the original DATA through the probe.

Use a disposable lab node with a verified restore path. No trigger is built
into the probe. The rack's ordinary site power command cannot isolate a board.
USAGE
}

fail() {
    echo "board-recovery: $*" >&2
    exit 1
}

# Every observation gets a fresh challenge. Adapter failures, a missed
# window or incomplete output are failures even if A is healthy later.
invoke() {
    local verb=$1
    local stage=$2
    local left=$((LIMIT - SECONDS))
    local input=/dev/null
    local token=""

    [ "$left" -gt 0 ] || fail "timeout before $stage"
    token=$(cat /proc/sys/kernel/random/uuid)
    STEP=$((STEP + 1))
    RESULT="$DIR/$STEP-$stage.json"
    echo "board-recovery node=$NODE target=$TARGET step=$stage"
    if [ "$verb" = observe ]; then
        input=$PROBE
    fi
    timeout -k 5 "$left" "$ADAPTER" "$verb" "$NODE" "$TARGET" \
        "$token" "$stage" <"$input" >"$RESULT.raw" ||
        fail "adapter failed at $stage"
    if [ "$verb" = observe ]; then
        jq -Rn --arg token "$token" '
            reduce inputs as $line ({};
                ($line | index("=")) as $i |
                ($line[:$i]) as $key |
                if ($i == null or $i == 0 or has($key)) then
                    error("invalid or duplicate probe field")
                else .[$key] = $line[$i+1:] end) |
            select(.token == $token and .end == $token) |
            if .operations then .operations |= (fromjson | .operations)
            else . end |
            if .receipt then .receipt |= fromjson else . end |
            if .status then .status |= fromjson else . end |
            if .recovery then .recovery |= fromjson else . end
        ' "$RESULT.raw" >"$RESULT"
    else
        jq -s --arg node "$NODE" --arg target "$TARGET" \
            --arg token "$token" --arg stage "$stage" '
            select(length == 1) | .[0] |
            select(.nodeId == $node and .target == $target and
                   .token == $token and .event == $stage)
        ' "$RESULT.raw" >"$RESULT"
    fi
    [ -s "$RESULT" ] || fail "missing or stale evidence at $stage"
}

require() {
    jq -e --arg node "$NODE" --arg board "$BOARD" \
        --arg target "$TARGET" "$1" "$RESULT" >/dev/null ||
        fail "unexpected evidence in $RESULT"
}

preflight() {
    invoke preflight capabilities
    require '
        .supported == true and .disposable == true and
        .reflashVerified == true and
        (.recoverySha256 | test("^[a-f0-9]{64}$")) and
        ($target != "power-loss" or .isolatedPower == true) and
        ($target != "backend-repair" or .backendSelection == true)
    '
    PROTECTED=$(jq -r .recoverySha256 "$RESULT")
}

observe() {
    local stage=$1
    local mode=$2
    local tries=$3
    local change=$4
    local previous=$STATE
    local root=A
    local next=A

    invoke observe "$stage"
    STATE=$RESULT
    case "$mode" in
        recovery|armed|unavailable) root=B ;;
    esac
    if [ "$tries" = 0 ]; then
        next=B
    fi

    require '
        .device == $board and
        (.kernel | test("^[a-f0-9-]{36}$")) and
        (.root != "B" or
            (.agent != "" and .agent != null and .starter == "" and
             .health != "" and .health != null and
             ($board != "anode" or .rf == "off"))) and
        (.mode != "confirmed" or
            (.health != "" and .health != null and
             .starter != "" and .starter != null))
    '
    if [ "$stage" = no-data ]; then
        require '.data == "missing" and .identity == null and
                 .receipt == null and .recovery.agent.phase == "unavailable"'
    else
        require '.data == "mounted" and .identity == $node and
                 (.factory | test("^[a-f0-9]{64}$"))'
        if [ -n "$BASE" ]; then
            jq -e --slurpfile old "$BASE" '.factory == $old[0].factory' \
                "$STATE" >/dev/null || fail "manufacturing data changed"
        fi
    fi
    if [ "$mode" = unavailable ]; then
        require '.root == "B" and .mode == "unavailable" and
                 .recovery.phase == "unavailable" and
                 .recovery.agent.phase == "unavailable"'
    else
        jq -e --arg mode "$mode" --arg root "$root" --arg next "$next" \
            --arg tries "$tries" '
            .mode == $mode and .tries == $tries and .next == $next and
            .board == .device and .root == $root and .current == .root and
            .kernel == .boot_id and (.generation | test("^[1-9][0-9]*$"))
            and (.repair | test("^[0-9]+$")) and
            (if .root == "A" then .release == .image and .image != ""
             else .recovery.current == "B" and
                  .recovery.bootId == .kernel end)
        ' "$STATE" >/dev/null || fail "wrong boot decision at $stage"
    fi

    if [ "$change" != any ]; then
        jq -e --slurpfile last "$previous" --arg change "$change" '
            (.kernel != $last[0].kernel) == ($change == "reboot") and
            (.mode == "unavailable" or
             ((.generation | tonumber) == (($last[0].generation | tonumber)
              + (if $change == "stable" then 0 else 1 end))))
        ' "$STATE" >/dev/null || fail "unexpected transition at $stage"
    fi
}

cleanup() {
    local rc=$?

    trap - EXIT INT TERM HUP
    LIMIT=$((SECONDS + 300))
    invoke cleanup restore
    require '.clean == true'
    [ "$(jq -r .recoverySha256 "$RESULT")" = "$PROTECTED" ] ||
        fail "protected recovery image changed"
    observe cleanup confirmed 2 any
    echo "board-recovery cleanup verified"
    exit "$rc"
}

enter_b() {
    invoke trigger request-b
    observe requested requested 0 saved
    observe rescue recovery 0 reboot
}

repair() {
    local action=$1
    local request=""
    local prior=$STATE
    local trial=""

    invoke trigger "$action"
    request=$RESULT
    require '.kind == "app" or .kind == "image"'
    if [ "$action" = backend-repair ]; then
        require '.source == "backend"'
    else
        require '.source == "local"'
    fi
    observe armed armed 1 saved
    jq -e --slurpfile job "$request" --slurpfile old "$prior" '
        $job[0] as $j |
        (.repair | tonumber) > ($old[0].repair | tonumber) and
        .receipt.repairId == (.repair | tonumber) and
        .receipt.repairId == $j.repairId and .receipt.nodeId == $j.nodeId and
        .receipt.board == .board and .receipt.bootId == .kernel and
        .receipt.kind == $j.kind and .receipt.release == $j.release and
        ($j.kind == "image" or
         ($j.app != null and $j.tag != null and
          .receipt.app == $j.app and .receipt.tag == $j.tag)) and
        .release == $j.release and (.receipt.phase == "trial-armed" or
        .receipt.phase == "prepared") and
        (.receipt.sha256 | test("^[a-f0-9]{64}$")) and
        .receipt.sha256 == $j.sha256
    ' "$STATE" >/dev/null || fail "repair does not match request"

    observe trial trial 0 reboot
    trial=$STATE
    if [ "$action" = bad-repair ]; then
        observe failed-trial recovery 0 reboot
        require '.reason == "trial-failed" and
                 .receipt.phase == "trial-failed"'
    else
        observe confirmed confirmed 2 saved
        require '.receipt.phase == "confirmed"'
        jq -e --slurpfile job "$request" '
            $job[0] as $j |
            if $j.kind == "app" then
                .receipt.app == $j.app and .receipt.tag == $j.tag and
                .status.starterd.recoveryRequired == false and
                ([.status.spaces[] | select(.name == $j.space or
                   $j.space == null) | .apps[] | select(.name == $j.app)]
                 | length == 1 and .[0].tag == $j.tag and
                   .[0].state == "running" and .[0].pid > 1)
            else .receipt.kind == "image" end
        ' "$STATE" >/dev/null || fail "wrong release after repair"
    fi
    jq -e --slurpfile job "$request" --slurpfile trial "$trial" '
        ($trial[0].repair | tonumber) == $job[0].repairId and
        $trial[0].image == $job[0].release and .repair == $trial[0].repair and
        .receipt.repairId == $job[0].repairId and
        .receipt.sha256 == $job[0].sha256 and .receipt.reportPending == false
    ' "$STATE" >/dev/null || fail "missing or unacknowledged repair result"
}

power_loss() {
    local point=""
    local before=""
    local event=""

    for point in boot-record activation rollback repair-write trial-arm; do
        if [ "$point" = repair-write ] || [ "$point" = trial-arm ]; then
            enter_b
        fi
        before=$STATE
        invoke trigger "cut-$point"
        event=$RESULT
        require '.powerLost == true and .isolatedPower == true'
        [ "$(jq -r .phase "$event")" = "$point" ] ||
            fail "missed power cut at $point"

        case "$point" in
            repair-write)
                observe interrupted recovery 0 reboot
                ;;
            trial-arm)
                # The durable one-shot was committed or the board stayed
                # safely on B. A confirmed boot alone proves neither.
                if jq -e '.armed == true' "$event" >/dev/null; then
                    observe interrupted trial 0 any
                    jq -e --slurpfile old "$before" --slurpfile e "$event" '
                        .kernel != $old[0].kernel and
                        (.generation | tonumber) ==
                            (($old[0].generation | tonumber) + 2) and
                        (.repair | tonumber) > ($old[0].repair | tonumber) and
                        .receipt.repairId == $e[0].repairId and
                        .receipt.sha256 == $e[0].sha256 and
                        .image == $e[0].release
                    ' "$STATE" >/dev/null || fail "unverified A selected"
                    observe confirmed confirmed 2 saved
                else
                    require '.armed == false'
                    observe interrupted recovery 0 reboot
                fi
                ;;
            boot-record)
                if jq -e '.persisted == false' "$event" >/dev/null; then
                    observe interrupted unavailable 0 reboot
                else
                    require '.persisted == true'
                    observe interrupted normal 1 reboot
                fi
                ;;
            activation|rollback)
                require '(.operationId | length > 0) and
                         (.previousTag | length > 0) and
                         (.candidateTag | length > 0) and
                         .candidateTag != .previousTag and
                         .candidateStarted == true'
                observe interrupted normal 1 reboot
                observe stable confirmed 2 saved
                jq -e --slurpfile event "$event" '
                    $event[0] as $e |
                    any(.operations[]; .operationId == $e.operationId and
                        .previousTag == $e.previousTag and
                        .candidateTag == $e.candidateTag and
                        .phase == "rolledBack" and .committed == false and
                        .activeTag == .previousTag and
                        .committedTag == .previousTag and
                        .reportPending == false)
                ' "$STATE" >/dev/null || fail "missing rollback after cut"
                ;;
        esac
        invoke trigger reset-fixture
        observe restored confirmed 2 any
    done
}

exercise() {
    local action=""
    local prior=""

    case "$TARGET" in
        boot-failed)
            invoke trigger fail-two-boots
            observe first normal 1 reboot
            observe second normal 0 reboot
            observe rescue recovery 0 reboot
            require '.reason == "boot-failed"'
            ;;
        direct-recovery)
            invoke trigger stall-starter
            require '.restarts > 0 and .restarts == .restartLimit'
            observe requested requested 0 saved
            require '.reason == "starter-stalled"'
            observe rescue recovery 0 reboot
            require '.reason == "starter-stalled"'
            ;;
        good-repair|backend-repair)
            enter_b
            repair "$TARGET"
            ;;
        bad-repair)
            enter_b
            repair bad-repair
            prior=$STATE
            invoke trigger replay-failed-repair
            [ "$(jq -r .repairId "$RESULT")" = "$(jq -r .repair "$prior")" ]
            observe rebooted recovery 0 reboot
            [ "$(jq -r .repair "$STATE")" = "$(jq -r .repair "$prior")" ]
            repair good-repair
            ;;
        watchdog)
            invoke trigger interrupt-starter
            observe restarted confirmed 2 stable
            jq -e --slurpfile old "$BASE" '
                .starter != $old[0].starter and .health == $old[0].health
            ' "$STATE" >/dev/null || fail "Starter did not restart alone"
            invoke trigger stop-healthd
            require '.cause == "watchdog" and .watchdogArmed == true'
            observe reset normal 1 reboot
            observe healthy confirmed 2 saved
            ;;
        power-loss)
            power_loss
            ;;
        storage-failure)
            for action in damaged-a bad-record no-data; do
                invoke trigger "$action"
                if [ "$action" = damaged-a ]; then
                    prior=$STATE
                    observe damaged-a recovery 0 any
                    require '.reason == "mount-failed" or
                             .reason == "boot-failed"'
                    [ "$(jq -r .kernel "$STATE")" != \
                      "$(jq -r .kernel "$prior")" ]
                elif [ "$action" = no-data ] && [ "$BOARD" = anode ]; then
                    # U-Boot state is independent of the missing DATA volume.
                    observe no-data recovery 0 reboot
                else
                    observe "$action" unavailable 0 reboot
                fi
                invoke trigger reset-fixture
                observe restored confirmed 2 any
            done
            ;;
        independent-b)
            enter_b
            invoke trigger disable-a-and-wan
            require '.offline == true and .aDisabled == true'
            observe offline recovery 0 stable
            prior=$STATE
            invoke trigger interrupt-agent
            observe restarted recovery 0 stable
            jq -e --slurpfile old "$prior" '
                .agent != $old[0].agent and .health == $old[0].health
            ' "$STATE" >/dev/null || fail "recovery did not restart alone"
            invoke trigger restore-wan
            require '.aDisabled == true and .status == 200 and
                     .checkin.mode == "recovery" and .checkin.board == $board'
            jq -e --slurpfile old "$prior" '
                .checkin.reason == $old[0].reason and
                .checkin.release == $old[0].release and
                .checkin.lastRepairId == ($old[0].repair | tonumber)
            ' "$RESULT" >/dev/null || fail "wrong recovery check-in"
            observe online recovery 0 stable
            require '(.mesh | length > 0)'
            ;;
    esac
}

if [ "${1:-}" = --help ]; then
    usage
    exit 0
fi

if [ "${1:-}" = --preflight ]; then
    [ "$#" = 3 ] || fail "expected --preflight NODE TARGET"
    NODE=$2
    TARGET=$3
else
    [ "$#" = 4 ] || fail "expected NODE TARGET RUN_DIR SECONDS"
    NODE=$1
    TARGET=$2
    [[ $4 =~ ^[1-9][0-9]{1,3}$ ]] || fail "invalid timeout"
    (( $4 >= 60 && $4 <= 7200 )) || fail "expected 60..7200 seconds"
    LIMIT=$((SECONDS + $4))
fi
ID='^uk-[a-z]{2}[0-9]{4}-(tnode|cnode|anode)-[a-z0-9]{2}-[a-z0-9]{4}$'
[[ $NODE =~ $ID && $NODE = "$ARM" ]] ||
    fail "ULAB_RECOVERY_ARM must match the physical node ID"
BOARD=${BASH_REMATCH[1]}
if [ "$BOARD" = tnode ]; then
    BOARD=com
fi
case "$TARGET" in
    boot-failed|direct-recovery|good-repair|backend-repair|bad-repair) ;;
    watchdog|power-loss|storage-failure|independent-b) ;;
    *) fail "unknown target $TARGET" ;;
esac
[[ $ADAPTER = /* && -f $ADAPTER && -x $ADAPTER ]] ||
    fail "ULAB_RECOVERY_ADAPTER must be an absolute executable"
[ -r "$PROBE" ] || fail "missing $PROBE"
for cmd in jq timeout mktemp; do
    command -v "$cmd" >/dev/null || fail "missing $cmd"
done
if [ "$1" = --preflight ]; then
    DIR=$(mktemp -d)
    trap 'rm -rf -- "$DIR"' EXIT
    preflight
    exit 0
fi
[ -d "$3" ] || fail "missing run directory"
DIR=$(mktemp -d "$3/$TARGET-$NODE.XXXXXX")
preflight
observe baseline confirmed 2 any
BASE=$STATE
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
exercise
