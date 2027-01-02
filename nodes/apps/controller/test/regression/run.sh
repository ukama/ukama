#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Linux host checks. Every serial endpoint is a private PTY or pipe.
set -euo pipefail

root=$(realpath "$(dirname "$0")/../..")
workDir=$(mktemp -d)
trap 'rm -rf -- "$workDir"' EXIT

# The decoder needs opaque API types and logging declarations only.
cat > "$workDir/ulfius.h" <<'EOF'
typedef void json_t;
typedef void json_error_t;
EOF

touch "$workDir/usys_types.h" "$workDir/usys_services.h"

cat > "$workDir/usys_log.h" <<'EOF'
static inline void quiet_log(const char *format, ...) {
    (void)format;
}
#define usys_log_error quiet_log
#define usys_log_warn  quiet_log
#define usys_log_info  quiet_log
#define usys_log_debug quiet_log
EOF

cd "$root"

flags=(-std=gnu11 -Wall -Wextra -Werror -O2 -pthread)
flags+=(-Iinc -Itest/fixtures/vedirect -I"$workDir")

if [[ "${SANITIZE:-0}" == 1 ]]; then
    flags+=(-g -fno-omit-frame-pointer -fsanitize=address,undefined -no-pie)
fi

sources=(src/vedirect_text.c src/drv_victron.c src/driver.c)
sources+=(src/metrics_store.c test/vedirect_peer.c)

"${CC:-cc}" "${flags[@]}" src/vedirect_text.c test/regression/stream.c \
    -o "$workDir/stream"
"$workDir/stream"

"${CC:-cc}" "${flags[@]}" "${sources[@]}" test/regression/replay.c \
    -lm -lutil -o "$workDir/replay"
"$workDir/replay"

"${CC:-cc}" "${flags[@]}" "${sources[@]}" src/alarms.c \
    test/regression/fields.c -lm -lutil -o "$workDir/fields"
"$workDir/fields"

"${CC:-cc}" "${flags[@]}" "${sources[@]}" src/alarms.c src/sample_loop.c src/firmware_serial.c \
    test/regression/reconnect.c -lm -lutil -o "$workDir/reconnect"
"$workDir/reconnect" "$workDir/serial"

"${CC:-cc}" "${flags[@]}" "${sources[@]}" src/alarms.c src/sample_loop.c \
    src/firmware_serial.c test/regression/fw_identity.c -lm -lutil \
    -o "$workDir/fw_identity"
"$workDir/fw_identity" "$workDir/fw-serial"
