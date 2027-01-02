#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Loopback only. Both the signer and the TLS key live in the test directory.
set -euo pipefail
umask 077

root=$(realpath "$(dirname "$0")/../..")
workDir=$(mktemp -d)
trap 'rm -rf -- "$workDir"' EXIT

cd "$root"
read -ra flags <<< "${CPPFLAGS:-} ${CFLAGS:-}"
read -ra ldflags <<< "${LDFLAGS:-}"
read -ra libs <<< "${LIBS:-}"
flags+=(-std=gnu11 -Wall -Wextra -Werror -pthread -Iinc)
flags+=(-UCONTROLLER_VENDOR_QUALIFIED -UCONTROLLER_VENDOR_TEST)
sources=(test/regression/fw_vendor.c src/firmware_manifest.c src/firmware_vendor.c)
libs+=(-ljansson -lcurl -lcrypto)

if [[ "${SANITIZE:-0}" == 1 ]]; then
    flags+=(-g -fno-omit-frame-pointer -fsanitize=address,undefined -no-pie)
fi

"${CC:-cc}" "${flags[@]}" "${sources[@]}" "${ldflags[@]}" "${libs[@]}" \
    -o "$workDir/default"

# Compile the test binary only after its isolated server has obtained a port.
python3 -B test/regression/vendor_origin.py "$workDir" "${CC:-cc}" \
    "${flags[@]}" "${sources[@]}" "${ldflags[@]}" "${libs[@]}"
