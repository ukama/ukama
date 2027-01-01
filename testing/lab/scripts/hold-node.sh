#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -eu

if [ "$#" -ne 3 ]; then
    echo "usage: $0 <target> <logical-node-id> <run-dir>" >&2
    exit 2
fi

TARGET="$1"
NODE_KEY="$2"
RUN_DIR="$3"
HOST_CONTROL="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/node-host-control.sh"
STATE_NAME="$(printf "%s" "$NODE_KEY" | tr -c 'A-Za-z0-9_.-' '-')"
STATE_FILE="$RUN_DIR/runtime-nodes/$STATE_NAME.env"
HOLD_DIR="$RUN_DIR/failure-controls/$TARGET"
HOLD_FILE="$HOLD_DIR/$STATE_NAME.env"
REBOOT_WAIT="${ULAB_HOLD_REBOOT_WAIT_SEC:-60}"

case "$REBOOT_WAIT" in
    ''|*[!0-9]*)
        echo "hold-node: ULAB_HOLD_REBOOT_WAIT_SEC must be whole seconds" >&2
        exit 2
        ;;
esac

if [ ! -f "$STATE_FILE" ]; then
    echo "hold-node: state not found $STATE_FILE" >&2
    exit 1
fi

# shellcheck disable=SC1090
. "$STATE_FILE"

if [ -z "${CONTAINER_NAME:-}" ]; then
    echo "hold-node: container missing in $STATE_FILE" >&2
    exit 1
fi

mkdir -p "$HOLD_DIR"

if [ -f "$HOLD_FILE" ]; then
    echo "hold-node: already held node=$NODE_KEY target=$TARGET"
    exit 0
fi

container_state() {
    STATE="$(podman inspect \
        --format '{{.State.Running}} {{.State.StartedAt}}' \
        "$CONTAINER_NAME" 2>&1)" || {
        echo "hold-node: podman inspect failed for $CONTAINER_NAME: $STATE" >&2
        exit 1
    }
}

case "$TARGET" in
    node_restart|site_restart)
        # A node stopped before it reboots fails the restart with a mesh 404.
        container_state
        BOOTED_AT="${STATE#* }"
        WAITED=0
        while [ "${STATE%% *}" = "true" ]; do
            if [ "${STATE#* }" != "$BOOTED_AT" ]; then
                echo "hold-node: node=$NODE_KEY rebooted and came back" \
                    "before the hold; raise ULAB_VNODE_RESTART_DELAY_SEC" >&2
                exit 1
            fi
            if [ "$WAITED" -ge "$REBOOT_WAIT" ]; then
                echo "hold-node: node=$NODE_KEY still running after" \
                    "${REBOOT_WAIT}s; the restart never reached it" >&2
                exit 1
            fi
            sleep 1
            WAITED=$((WAITED + 1))
            container_state
        done
        echo "hold-node: node=$NODE_KEY went down for reboot after ${WAITED}s"
        ;;
esac

if podman inspect "$CONTAINER_NAME" >/dev/null 2>&1; then
    "$HOST_CONTROL" stop "$CONTAINER_NAME"
fi

{
    echo "LOGICAL_NODE_ID=$NODE_KEY"
    echo "CONTAINER_NAME=$CONTAINER_NAME"
} > "$HOLD_FILE"

echo "node-held node=$NODE_KEY container=$CONTAINER_NAME target=$TARGET"
