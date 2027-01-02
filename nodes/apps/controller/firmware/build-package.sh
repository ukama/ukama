#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Add signed VENDOR metadata to a controller package. Keep the trust key
# on the build host and provision it independently on the cNode.
set -euo pipefail
export LC_ALL=C

readonly MAX_MANIFEST_SIZE=16384
workDir=""

fail() {

    printf '%s\n' "$1" >&2
    exit 1
}

verify_metadata() {

    local manifest="$1"
    local signature="$2"
    local publicKey="$3"
    local file=""
    local size=0

    for file in "$manifest" "$signature" "$publicKey"; do
        if [[ ! -f "$file" || ! -r "$file" ]]; then
            fail "Cannot read $file"
        fi
    done

    # Verify the exact bytes that app_builder will package.
    head -c "$((MAX_MANIFEST_SIZE + 1))" -- "$manifest" > "$workDir/manifest.json"
    head -c 65 -- "$signature" > "$workDir/manifest.sig"
    size=$(stat -c %s "$workDir/manifest.json")

    if (( size == 0 || size > MAX_MANIFEST_SIZE )); then
        fail "Invalid manifest size"
    elif [[ $(stat -c %s "$workDir/manifest.sig") != 64 ]]; then
        fail "Expected a 64-byte detached Ed25519 signature"
    fi

    if ! openssl pkey -pubin -in "$publicKey" -text -noout |
            grep -Fxi 'ED25519 Public-Key:' >/dev/null; then
        fail "Expected a PEM Ed25519 public key"
    fi

    if ! openssl pkeyutl -verify -rawin -pubin -inkey "$publicKey" \
            -in "$workDir/manifest.json" -sigfile "$workDir/manifest.sig"; then
        fail "Manifest signature verification failed"
    fi

    if ! jq -es 'length == 1 and .[0].source == "VENDOR"' \
            "$workDir/manifest.json" >/dev/null; then
        fail "Expected a single VENDOR manifest"
    fi

    chmod 0444 "$workDir/manifest.json" "$workDir/manifest.sig"
}

build_package() {

    cp builder/configs/controllerd.toml controllerd.toml
    cat >> controllerd.toml <<'EOF'

[build-rootfs]
    mkdir="/firmware"
[build-conf]
    from="/manifest.json"
    to="/firmware/manifest.json"
[build-misc]
    from="/manifest.sig"
    to="/firmware/manifest.sig"
EOF

    UKAMA_ROOT="$workDir" UKAMA_SKIP_LATEST_LINK=1 \
        builder/app_builder --create --config "$workDir/controllerd.toml"
}

publish_package() {

    local outputDir="$1"
    local archive=""
    local name=""
    local packages=()

    shopt -s nullglob
    packages=(build/pkgs/controller_*.tar.gz)
    if (( ${#packages[@]} != 1 )); then
        fail "Expected one controller package"
    fi

    archive="${packages[0]}"
    name=$(basename "$archive" .tar.gz)
    printf '%s\n' "$name/firmware/" "$name/firmware/manifest.json" \
        "$name/firmware/manifest.sig" > expected.txt
    if ! tar -tzf "$archive" "$name/firmware/" | sort | cmp - expected.txt; then
        fail "Unexpected firmware directory contents"
    fi

    tar -xOzf "$archive" "$name/firmware/manifest.json" | cmp - manifest.json
    tar -xOzf "$archive" "$name/firmware/manifest.sig" | cmp - manifest.sig
    tar -xOzf "$archive" "$name/sbin/controllerd" | cmp - nodes/apps/controller/controllerd

    mv -T -- "$archive" "$outputDir/$name.tar.gz"
    printf 'Verified %s/%s.tar.gz\n' "$outputDir" "$name"
}

main() {

    local root=""
    local outputDir=""

    if (( $# != 3 )); then
        fail "Usage: $0 MANIFEST SIGNATURE PUBLIC_KEY"
    fi

    root=$(realpath "$(dirname "$0")/../../../..")
    outputDir="$root/build/victron"
    if [[ ! -x "$root/builder/app_builder" ]]; then
        fail "Run make -C builder app_builder"
    fi

    # Use an isolated build/pkgs directory, preserving standard packages.
    mkdir -p "$outputDir"
    workDir=$(mktemp -d "$outputDir/.package.XXXXXXXX")
    trap 'rm -rf -- "$workDir"' EXIT
    verify_metadata "$1" "$2" "$3"

    ln -s "$root/nodes" "$workDir/nodes"
    ln -s "$root/builder" "$workDir/builder"
    cd "$workDir"
    build_package
    publish_package "$outputDir"
}

main "$@"
