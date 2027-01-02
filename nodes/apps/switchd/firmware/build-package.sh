#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Build a switch.d package with one approved Tycon application image.

set -euo pipefail
export LC_ALL=C

# Leave room for the final short TFTP block before the block number wraps.
readonly MAX_IMAGE_SIZE=$((65535 * 512 - 1))

# The EXIT trap needs this path after main returns.
workDir=""

fail() {

    printf '%s\n' "$*" >&2
    exit 1
}

validate_inputs() {

    local image="$1"
    local fromVersion="$2"
    local toVersion="$3"
    local approvedHash="$4"
    local versionPattern='^[a-zA-Z0-9][a-zA-Z0-9._+-]{0,62}$'

    if [[ ! -f "$image" ]]; then
        fail "Application image is not a regular file: $image"
    elif [[ ! -r "$image" ]]; then
        fail "Cannot read application image: $image"
    fi

    if [[ ! "$approvedHash" =~ ^[a-f0-9]{64}$ ]]; then
        fail "Invalid SHA-256"
    fi

    if [[ ! "$fromVersion" =~ $versionPattern ]]; then
        fail "Invalid source version: $fromVersion"
    elif [[ ! "$toVersion" =~ $versionPattern ]]; then
        fail "Invalid target version: $toVersion"
    elif [[ "$fromVersion" == "$toVersion" ]]; then
        fail "Source and target versions must differ"
    fi
}

prepare_firmware() {

    local fromVersion="$1"
    local toVersion="$2"
    local approvedHash="$3"
    local imageSize=0

    imageSize=$(stat -c %s tycon.bin)

    if (( imageSize == 0 )); then
        fail "Application image is empty"
    elif (( imageSize > MAX_IMAGE_SIZE )); then
        fail "Application image exceeds $MAX_IMAGE_SIZE bytes"
    fi

    if ! printf '%s  tycon.bin\n' "$approvedHash" | sha256sum -c -; then
        fail "Application image does not match the approved SHA-256"
    fi

    cat > manifest.json <<EOF
{
    "filename": "tycon.bin",
    "from": "$fromVersion",
    "version": "$toVersion",
    "size": $imageSize,
    "sha256": "$approvedHash"
}
EOF

    chmod 0444 manifest.json tycon.bin
}

build_package() {

    # Extend a private copy of the standard switch.d configuration.
    cat builder/configs/switchd.toml > switchd.toml

    cat >> switchd.toml <<'EOF'

[build-rootfs]
    mkdir="/firmware"
[build-conf]
    from="/manifest.json"
    to="/firmware/manifest.json"
[build-misc]
    from="/tycon.bin"
    to="/firmware/tycon.bin"
EOF

    UKAMA_ROOT="$workDir" UKAMA_SKIP_LATEST_LINK=1 \
        builder/app_builder --create --config "$workDir/switchd.toml"
}

verify_file() {

    local archive="$1"
    local member="$2"
    local sourceFile="$3"

    if ! tar -xOzf "$archive" "$member" | cmp - "$sourceFile"; then
        fail "Package verification failed for $member"
    fi
}

publish_package() {

    local outputDir="$1"
    local archive=""
    local name=""
    local packages=()

    shopt -s nullglob
    packages=(build/pkgs/switch_*.tar.gz)

    if (( ${#packages[@]} == 0 )); then
        fail "The builder did not produce a switch package"
    elif (( ${#packages[@]} > 1 )); then
        fail "The builder produced more than one switch package"
    else
        archive="${packages[0]}"
    fi

    name=$(basename "$archive" .tar.gz)

    verify_file "$archive" "$name/firmware/manifest.json" manifest.json
    verify_file "$archive" "$name/firmware/tycon.bin" tycon.bin
    verify_file "$archive" "$name/sbin/switch.d" nodes/apps/switchd/switch.d

    mv -T "$archive" "$outputDir/$name.tar.gz"
    printf 'Verified %s/%s.tar.gz\n' "$outputDir" "$name"
}

main() {

    local root=""
    local outputDir=""
    local image=""
    local fromVersion=""
    local toVersion=""
    local approvedHash=""

    if (( $# != 4 )); then
        fail "Usage: $0 IMAGE FROM_VERSION TO_VERSION APPROVED_SHA256"
    fi

    image="$1"
    fromVersion="$2"
    toVersion="$3"
    approvedHash="${4,,}"

    root=$(realpath "$(dirname "$0")/../../../..")
    outputDir="$root/build/tycon"

    if [[ ! -x "$root/builder/app_builder" ]]; then
        fail "Run make -C builder app_builder"
    fi

    validate_inputs "$image" "$fromVersion" "$toVersion" "$approvedHash"

    # Isolate the builder's build/pkgs directory from regular app releases.
    mkdir -p "$outputDir"
    workDir=$(mktemp -d "$outputDir/.package.XXXXXXXX")
    trap 'rm -rf -- "$workDir"' EXIT

    ln -s "$root/nodes" "$workDir/nodes"
    ln -s "$root/builder" "$workDir/builder"

    # Copy before changing directories so relative image paths work.
    # One extra byte lets us detect an oversized image without copying it all.
    head -c "$((MAX_IMAGE_SIZE + 1))" -- "$image" > "$workDir/tycon.bin"
    cd "$workDir"

    prepare_firmware "$fromVersion" "$toVersion" "$approvedHash"
    build_package
    publish_package "$outputDir"
}

main "$@"
