#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -euo pipefail
umask 077
cd "$(dirname "$0")/.."
workDir=$(mktemp -d)
trap 'rm -rf -- "$workDir"' EXIT

read -ra flags <<< "${CPPFLAGS:-} ${CFLAGS:-}"
read -ra link <<< "${LDFLAGS:-}"
flags+=(
    -std=gnu11
    -Wall
    -Wextra
    -Werror
    -pthread
    -O2
    -Iinc
)
if [[ ${SANITIZE:-0} == 1 ]]; then
    flags+=(
        -g
        -fsanitize=address,undefined
        -no-pie
        -fno-omit-frame-pointer
    )
fi
cc=${CC:-cc}
"$cc" "${flags[@]}" test/can_peer.c -o "$workDir/can_peer"
if [[ $1 == core ]]; then
    "$cc" "${flags[@]}" src/drv_pylontech.c test/decoder.c \
        -lm \
        -o "$workDir/decoder"
    "$cc" "${flags[@]}" -DBATTERY_TEST=1 src/can_transport.c test/transport.c \
        -o "$workDir/transport"
    "$cc" "${flags[@]}" test/expiry.c \
        src/{drv_pylontech,metrics_store,limits,alarms}.c \
        -Wl,--wrap=clock_gettime \
        -o "$workDir/expiry"

    "$workDir/decoder"
    "$workDir/expiry"
    "$workDir/transport"
    "$workDir/can_peer" --stdout --count 1 >"$workDir/cycle"
    if [[ $(wc -c <"$workDir/cycle") != 96 ]]; then
        echo "Expected six classic CAN frames" >&2
        exit 1
    fi
    echo "PASS  Emulator produces six classic CAN frames"
    bash -n test/test_api.sh
    sh -n test/test_vcan.sh
    exit 0
fi

# Isolate host-only platform adapters. Use actual HTTP and JSON libraries.
cat > "$workDir/usys_log.h" <<'EOF'
#include <stdio.h>
enum { USYS_LOG_TRACE, USYS_LOG_DEBUG, USYS_LOG_INFO };
#define usys_log_set_service(v) ((void)(v))
#define usys_log_set_level(v) ((void)(v))
#define usys_log_info(...) ((void)0)
#define usys_log_warn(...) fprintf(stderr, __VA_ARGS__)
#define usys_log_error(...) fprintf(stderr, __VA_ARGS__)
EOF
cat > "$workDir/usys_getopt.h" <<'EOF'
#include <getopt.h>
typedef struct option UsysOption;
#define usys_getopt_long getopt_long
EOF
cat > "$workDir/usys_services.h" <<'EOF'
#define SERVICE_NOTIFY "notify"
EOF
cat > "$workDir/usys_file.h" <<'EOF'
#include <stdlib.h>
#include <string.h>
static inline int usys_find_service_port(char *name) {

    const char *port = getenv("TEST_NOTIFY_PORT");

    if (port && !strcmp(name, "notify")) {
        return atoi(port);
    }
    return 0;
}
EOF
echo '#define VERSION "battery-host"' >"$workDir/version.h"
libs=(
    -lulfius
    -lorcania
    -lyder
    -ljansson
    -lcurl
)
for testMode in 0 1; do
    "$cc" "${flags[@]}" -I"$workDir" \
        -DBATTERY_TEST="$testMode" src/*.c \
        "${link[@]}" "${libs[@]}" -o "$workDir/battery-$testMode"
    if [[ $1 == host ]]; then
        install -m 0755 "$workDir/battery-0" test/battery-host
        exit 0
    fi
done
python3 -B test/check_api.py "$workDir"
