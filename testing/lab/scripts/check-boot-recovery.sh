#!/bin/bash

# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NODE_ID=uk-sa2602-cnode-v0-311d
WORK=""

usage() {
    cat <<'USAGE'
Usage: check-boot-recovery.sh [--agent] [repo-root]

Run the CNode selector against private boot IDs and a temporary DATA mount.
Requires Linux user and mount namespaces, util-linux, GNU make and a host
C compiler. The repository defaults to UKAMA_REPO_ROOT or this checkout.

--agent  Also check the recovery heartbeat and rejected repairs in B.
         Needs jq, sha256sum and development libraries for libarchive,
         libcurl, Jansson, OpenSSL and zlib.

No board, disk image, watchdog or reboot is needed.
USAGE
}

die() {
    printf 'FAIL  %s\n' "$*" >&2
    exit 1
}

# Build only from sources. Keep installed binaries and board builds untouched.
build_tools() {
    local system="$1/nodes/ukamaOS/distro/system"
    local agent="$2"
    local part=""
    local parts=(bootctl)

    if [ "$agent" = yes ]; then
        parts+=(healthd recovery)
        mkdir starterd
        cp -R "$system/starterd"/{src,inc} starterd/
        cp -R "$system/../platform/sys/inc" platform
    fi

    for part in "${parts[@]}"; do
        mkdir "$part"
        cp -R "$system/$part"/{Makefile,src,inc} "$part/"
        make -s -C "$part" UKAMA_CONFIG=/dev/null BOARD=cnode \
            PROC_DIR=proc RUN_DIR=run DATA_DIR=data RELEASE_FILE=release \
            NODE_ID_FILE=data/identity/nodeid PLATFORM_INC_SYS=../platform \
            ROOT_DIR=rescue LIVE_PROC=proc SYS_DIR=sys LOCAL_DIR=local \
            WATCHDOG=absent REBOOT=absent MANAGER=absent A_DEVICE=absent
    done
}

expect_state() {
    local state=""
    local field=""

    state="$(./bootctl/bootctl status)"
    for field in "$@"; do
        if ! grep -Fxq "$field" <<< "$state"; then
            echo "$state" >&2
            die "expected boot state $field"
        fi
    done
}

expect_failure() {
    local rc=0

    "$@" >last-error 2>&1 || rc=$?
    if [ "$rc" -ne 1 ]; then
        cat last-error >&2
        die "expected rejection from $* (exit $rc)"
    fi
}

# A reset loses the runtime marker. DATA survives across selector processes.
next_boot() {
    local expected="$1"
    local code="${2:-0}"
    local root=""
    local rc=0

    rm -f run/bootctl/root
    cat /proc/sys/kernel/random/uuid >proc/sys/kernel/random/boot_id
    root="$(./bootctl/bootctl select 2>last-error)" || rc=$?
    if [ "$root" != "$expected" ] || [ "$rc" -ne "$code" ]; then
        cat last-error >&2
        die "selector returned '$root' (exit $rc), wanted $expected ($code)"
    fi
}

check_factory() {
    local state=data/boot/state

    mkdir -p proc/sys/kernel/random run data
    echo ukama.board=cnode >proc/cmdline
    echo 1.0 >release
    next_boot B 1
    mount -t tmpfs -o mode=700,size=8M tmpfs data
    mkdir -p data/identity data/factory/sys
    echo "$NODE_ID" >data/identity/nodeid
    echo cm5 >data/factory/sys/inventory
    ./bootctl/bootctl init 1.0
    expect_state mode=ready tries=2

    # Interrupt the second generation-one write, then retry factory init.
    rm "$state/odd"
    next_boot B 1
    head -c 16 "$state/even" >"$state/state.pending"
    expect_failure ./bootctl/bootctl init 2.0
    ./bootctl/bootctl init 1.0
    expect_state mode=ready generation=1 tries=2 release=1.0
    echo "PASS  Missing DATA, incomplete state and factory retry"
}

check_agent() {
    local repair=data/recovery/repair-1.json
    local digest=""
    local file=""

    mkdir rescue
    mount -t tmpfs -o ro,size=1M tmpfs rescue
    expect_failure ./healthd/healthd B --once
    expect_failure ./recovery/recovery once
    ./recovery/recovery status | jq -e '.agent.phase == "waiting"' >/dev/null
    ./healthd/healthd B --once
    echo "PASS  Recovery heartbeat observed by healthd"

    digest="$(printf 'GOOD' | sha256sum)"
    digest="${digest%% *}"
    file="data/recovery/$digest"
    jq -n --arg id "$NODE_ID" --arg sha "$digest" '{
        nodeId: $id, board: "cnode", release: "1.0", repairId: 1,
        kind: "app", space: "boot", app: "meshd", tag: "2.0",
        sha256: $sha, size: 4
    }' >data/recovery/request.json

    printf 'BAD!' >"$file"
    expect_failure ./recovery/recovery once
    ./recovery/recovery status | jq -e '.agent.phase == "rejected"' >/dev/null
    jq -e '.phase == "artifact-unavailable" and .reportPending == true' \
        "$repair" >/dev/null
    expect_state mode=recovery current=B next=B tries=0 repair=0
    echo "PASS  Bad digest rejected and failure queued on DATA"

    # A matching digest gets as far as opening the absent production device.
    printf 'GOOD' >"$file"
    expect_failure ./recovery/recovery once
    jq -e '.phase == "failed" and .reportPending == true' "$repair" >/dev/null
    expect_state mode=recovery current=B next=B tries=0 repair=0
    echo "PASS  Unavailable repair target leaves the node in B"
}

check_trials() {
    ./bootctl/bootctl trial 1.1 2
    expect_state current=B mode=armed tries=1 next=A repair=2
    next_boot A
    expect_state current=A mode=trial tries=0 next=B
    expect_failure ./bootctl/bootctl confirm
    next_boot B
    expect_state current=B mode=recovery reason=trial-failed tries=0
    expect_failure ./bootctl/bootctl trial 1.1 2
    echo "PASS  Release mismatch, failed trial and replayed repair ID"

    echo 1.2 >release
    ./bootctl/bootctl trial 1.2 3
    next_boot A
    expect_state current=A mode=trial tries=0 repair=3 release=1.2
    ./bootctl/bootctl confirm
    expect_state mode=confirmed tries=2 next=A
    next_boot A
    expect_state mode=normal tries=1 release=1.2 repair=3
    ./bootctl/bootctl confirm
    echo "PASS  Confirmed repair restores both attempts across reset"
}

run_checks() {
    check_factory
    next_boot A
    expect_state current=A mode=normal tries=1 next=A
    next_boot A
    expect_state current=A mode=normal tries=0 next=B
    next_boot B
    expect_state current=B mode=recovery reason=boot-failed tries=0
    echo "PASS  Two unconfirmed A boots select B"

    if [ "$1" = yes ]; then
        check_agent
    fi
    check_trials

    ./bootctl/bootctl recovery management-failed
    expect_state current=A mode=requested next=B tries=0
    next_boot B
    expect_state current=B mode=recovery reason=management-failed
    echo "PASS  Explicit recovery request selects B on the next boot"

    ./bootctl/bootctl trial 1.2 4
    next_boot A
    ./bootctl/bootctl fallback
    expect_state current=B mode=recovery reason=mount-failed tries=0
    grep -Fxq "$NODE_ID" data/identity/nodeid
    grep -Fxq cm5 data/factory/sys/inventory
    echo "PASS  Failed A mount selects B and DATA markers survive"

    echo corrupt >data/boot/state/odd
    next_boot B 1
    echo "PASS  Corrupt state returns B and a selector error"
}

main() {
    local agent=no
    local repo="${UKAMA_REPO_ROOT:-$SCRIPT_DIR/../../..}"
    local script="$SCRIPT_DIR/check-boot-recovery.sh"

    case "${1:-}" in
        -h|--help)
            usage
            return
            ;;
        --agent)
            agent=yes
            shift
            ;;
    esac
    if [ "$#" -gt 1 ]; then
        usage >&2
        exit 2
    fi

    repo="$(cd "${1:-$repo}" && pwd -P)"
    umask 077
    WORK="$(mktemp -d "${TMPDIR:-/tmp}/ukama-boot.XXXXXXXX")"
    trap 'rm -rf -- "$WORK"' EXIT
    (
        cd "$WORK"
        build_tools "$repo" "$agent"
        # The namespace owns all mounts and disappears before cleanup.
        unshare --user --map-root-user --mount --propagation private \
            bash -s -- "$script" "$agent" <<'CHECK'
source "$1"
run_checks "$2"
CHECK
    )
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    main "$@"
fi
