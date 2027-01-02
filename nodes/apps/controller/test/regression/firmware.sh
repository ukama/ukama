#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Exercise the real HTTP and serial workers on a host with no Ukama services.
set -euo pipefail
umask 077

root=$(realpath "$(dirname "$0")/../..")
workDir=$(mktemp -d)
trap 'rm -rf -- "$workDir"' EXIT
cd "$root"

read -ra flags <<< "${CPPFLAGS:-} ${CFLAGS:-}"
read -ra ldflags <<< "${LDFLAGS:-}"
read -ra libs <<< "${LIBS:-}"
flags+=(-std=gnu11 -Wall -Wextra -Werror -pthread -I"$workDir" -Iinc)
flags+=(-UCONTROLLER_VENDOR_QUALIFIED -UCONTROLLER_DUP_QUALIFIED)
flags+=(-UCONTROLLER_VENDOR_TEST -DCONTROLLER_VENDOR_TEST=1)
if [[ "${SANITIZE:-0}" == 1 ]]; then
    flags+=(-g -fno-omit-frame-pointer -fsanitize=address,undefined -no-pie)
fi

mkdir "$workDir/store"
"${CC:-cc}" "${flags[@]}" test/regression/fw_store.c src/firmware_store.c \
    "${ldflags[@]}" "${libs[@]}" -ljansson -lcrypto -o "$workDir/test-store"
(cd "$workDir/store" && ../test-store)

# Stub only service discovery, logging and thin platform wrappers.
touch "$workDir"/{log,usys_api,usys_file,usys_getopt,usys_log,usys_mem}.h
touch "$workDir"/{usys_services,usys_string,usys_types,version}.h
cat > "$workDir/platform.h" <<'EOF'
#include <getopt.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct option UsysOption;
#define VERSION "dev05abc-test"
#define SERVICE_CONTROLLER "controller.d"
#define SERVICE_NOTIFY "notify.d"
#define SERVICE_NODE "node.d"
#define USYS_TRUE true
#define USYS_FALSE false
#define usys_getopt_long getopt_long
#define usys_calloc calloc
#define usys_free free
#define usys_exit exit
#define usys_puts puts
enum { USYS_LOG_TRACE, USYS_LOG_DEBUG, USYS_LOG_INFO };
static inline int usys_find_service_port(const char *name) {

    const char *port = getenv("TEST_PORT");

    if (port && !strcmp(name, SERVICE_CONTROLLER)) {
        return atoi(port);
    }
    return 0;
}
static inline void quiet_log(const char *format, ...) {
    (void)format;
}
#define usys_log_trace quiet_log
#define usys_log_debug quiet_log
#define usys_log_info quiet_log
#define usys_log_warn quiet_log
#define usys_log_error quiet_log
#define log_debug quiet_log
#define log_error quiet_log
#define usys_log_set_level(value) ((void)(value))
#define usys_log_set_service(value) ((void)(value))
EOF

port=$(python3 -c 'import socket
with socket.socket() as sock:
    sock.bind(("127.0.0.1", 0))
    print(sock.getsockname()[1])')

"${CC:-cc}" "${flags[@]}" -include "$workDir/platform.h" \
    -DCONTROLLER_VENDOR_TEST_PORT="$port" src/*.c "${ldflags[@]}" "${libs[@]}" \
    -lulfius -lorcania -lyder -ljansson -lm -lcurl -lcrypto -o "$workDir/controllerd"

python3 -B test/regression/maintenance.py "$workDir" "$workDir/controllerd" "$port"
