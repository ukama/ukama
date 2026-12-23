#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -eu

if [ "$#" -ne 3 ] && [ "$#" -ne 4 ]; then
    echo "usage: $0 <ue-id-or-ref> <amount-mb> <run-dir>" \
        "[accept-delivered-before-block]" >&2
    exit 2
fi

UE_KEY="$1"
AMOUNT_MB="$2"
RUN_DIR="$3"
ACCEPT_DELIVERED="${4:-}"

case "$ACCEPT_DELIVERED" in
    ''|accept-delivered-before-block) ;;
    *)
        echo "unknown traffic option: $ACCEPT_DELIVERED" >&2
        exit 2
        ;;
esac
STATE_FILE="$RUN_DIR/runtime-ues/$(printf "%s" "$UE_KEY" | tr -c 'A-Za-z0-9_.-' '-').env"
ATTEMPT_TIMEOUT_SEC="${ULAB_TRAFFIC_ATTEMPT_TIMEOUT_SEC:-60}"

case "$ATTEMPT_TIMEOUT_SEC" in
    ''|*[!0-9]*)
        echo "invalid ULAB_TRAFFIC_ATTEMPT_TIMEOUT_SEC: $ATTEMPT_TIMEOUT_SEC" >&2
        exit 2
        ;;
esac

if [ "$ATTEMPT_TIMEOUT_SEC" -eq 0 ]; then
    echo "ULAB_TRAFFIC_ATTEMPT_TIMEOUT_SEC must be greater than zero" >&2
    exit 2
fi

if [ ! -f "$STATE_FILE" ]; then
    echo "UE state not found: $STATE_FILE" >&2
    exit 1
fi

# shellcheck disable=SC1090
. "$STATE_FILE"

if [ ! -x "$UE_DIR/scripts/traffic-ue.sh" ]; then
    echo "missing $UE_DIR/scripts/traffic-ue.sh" >&2
    exit 1
fi

if [ -z "${UE_CONTAINER:-}" ]; then
    echo "UE_CONTAINER missing in $STATE_FILE" >&2
    exit 1
fi

if [ -z "${MEDIA_IP:-}" ]; then
    echo "MEDIA_IP missing in $STATE_FILE" >&2
    exit 1
fi

if ! podman inspect -f '{{.State.Running}}' "$UE_CONTAINER" 2>/dev/null | grep -q '^true$'; then
    echo "UE container is not running: $UE_CONTAINER" >&2
    podman ps -a --filter "name=$UE_CONTAINER" >&2 || true
    podman logs --tail 120 "$UE_CONTAINER" >&2 || true
    exit 1
fi

if ! podman exec "$UE_CONTAINER" test -d /sys/class/net/tun0; then
    echo "UE tun0 not found in $UE_CONTAINER" >&2
    podman exec "$UE_CONTAINER" ip addr >&2 || true
    podman logs --tail 120 "$UE_CONTAINER" >&2 || true
    exit 1
fi

# Force only the media target through the UE tunnel. Without this route,
# traffic may use the UE container's podman eth0 path and never enter
# EPCEMU/PCRF.
podman exec "$UE_CONTAINER" \
    ip route replace "$MEDIA_IP/32" dev tun0

echo "traffic route ue=$UE_KEY media=$MEDIA_IP via=tun0"
podman exec "$UE_CONTAINER" ip route get "$MEDIA_IP" || true

CLIENT_LOG="$(mktemp)"
SERVER_LOG="$(mktemp)"
trap 'rm -f "$CLIENT_LOG" "$SERVER_LOG"' EXIT
SINCE="$(date -u +%Y-%m-%dT%H:%M:%S.%NZ)"

echo "traffic ue=$UE_KEY imsi=$IMSI mb=$AMOUNT_MB media=$MEDIA_IP"
if timeout -k 5s "${ATTEMPT_TIMEOUT_SEC}s" \
    env MEDIA_IP="$MEDIA_IP" HTTP_PORT=8080 IPERF_PORT=5201 \
    IPERF_TIMEOUT_SEC="$ATTEMPT_TIMEOUT_SEC" \
    "$UE_DIR/scripts/traffic-ue.sh" --imsi "$IMSI" --mode iperf \
    --mb "$AMOUNT_MB" >"$CLIENT_LOG" 2>&1; then
    cat "$CLIENT_LOG"
else
    traffic_rc=$?
    cat "$CLIENT_LOG"
    if [ "$traffic_rc" -eq 124 ] || [ "$traffic_rc" -eq 137 ]; then
        echo "traffic transfer timed out after ${ATTEMPT_TIMEOUT_SEC}s" >&2
    else
        echo "traffic transfer failed rc=$traffic_rc" >&2
    fi
    if [ -z "$ACCEPT_DELIVERED" ]; then
        exit 1
    fi

    expected_bytes=$((AMOUNT_MB * 1048576))
    received_bytes=0
    if [ -n "${MEDIA_CONTAINER:-}" ] &&
        podman logs --since "$SINCE" "$MEDIA_CONTAINER" >"$SERVER_LOG" 2>&1; then
        received_bytes="$(python3 "$(dirname "$0")/traffic-received-bytes.py" \
            "$CLIENT_LOG" "$SERVER_LOG")" || received_bytes=0
    fi
    case "$received_bytes" in
        ''|*[!0-9]*) received_bytes=0 ;;
    esac
    if [ "$received_bytes" -lt "$expected_bytes" ]; then
        echo "traffic not delivered before block ue=$UE_KEY" \
            "received=$received_bytes expected=$expected_bytes" >&2
        exit 1
    fi
    echo "traffic-delivered-before-block ue=$UE_KEY" \
        "received=$received_bytes expected=$expected_bytes"
fi
echo "traffic-complete ue=$UE_KEY imsi=$IMSI mb=$AMOUNT_MB"
