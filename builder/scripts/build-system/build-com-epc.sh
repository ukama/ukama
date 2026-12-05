#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
# Copyright (c) 2026-present, Ukama Inc.

# Build the private EPC checkout and package its runtime for starter.d.
set -euo pipefail
export LC_ALL=C

fail() {
    echo "EPC build: $*" >&2
    exit 1
}

read_arguments() {
    if [ "$#" -ne 3 ]; then
        fail "Usage: $0 UKAMA_ROOT EPC_CHECKOUT OUTPUT"
    fi

    ukama_root=$(realpath -e -- "$1")
    epc_checkout=$(realpath -e -- "$2")
    output_archive=$3

    builder="$ukama_root/builder"
    staged_source="$ukama_root/nodes/apps/epc"
    epc_package="$staged_source/build/container/package"

    source "$builder/scripts/build-system/pkg-utils.sh"
    source "$builder/scripts/build-system/validate-com-image.sh"
}

read_recipe() {
    local recipe="$builder/configs/epc.toml"
    local filename='[A-Za-z0-9_-][A-Za-z0-9._-]*'
    local source_pattern="^/nodes/configs/apps/epc/$filename$"
    local package_pattern="^/conf/$filename$"
    local config_source config_dir

    if [ ! -s "$recipe" ]; then
        fail "Missing app recipe: $recipe"
    fi
    config_source=$(_manifest_toml_value "$recipe" build-conf from)
    config_target=$(_manifest_toml_value "$recipe" build-conf to)
    config_dir=$(_manifest_toml_value "$recipe" build-rootfs mkdir)

    if [[ ! $config_source =~ $source_pattern ]]; then
        fail "Invalid config source in $recipe: $config_source"
    fi
    if [[ $config_dir != /conf || ! $config_target =~ $package_pattern ]]; then
        fail "Invalid config paths in $recipe: $config_dir, $config_target"
    fi
    runtime_config="$ukama_root$config_source"
    if [ ! -s "$runtime_config" ]; then
        fail "Missing node config declared by $recipe: $runtime_config"
    fi
}

prepare_workspace() {
    local output_dir
    local version_format='^[A-Za-z0-9][A-Za-z0-9._-]*$'

    version=$("$ukama_root/nodes/utils/scripts/generate_version.sh" --print)
    if [[ ! $version =~ $version_format ||
          $version == latest || $version == *..* ]]; then
        fail "Unsupported starter.d package version: $version"
    fi

    # Building beside the output allows a single rename after validation.
    output_dir=$(dirname -- "$output_archive")
    output_dir=$(realpath -e -- "$output_dir")
    work_dir=$(mktemp -d "$output_dir/.com-epc.XXXXXXXX")
    owns_source=no
    trap cleanup EXIT
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 143' TERM

    app_name="epc_$version"
    payload_dir="$work_dir/$app_name"
    archive="$work_dir/build/pkgs/$app_name.tar.gz"
}

cleanup() {
    local status=$?
    trap - EXIT
    trap '' HUP INT TERM

    if [ "$owns_source" = yes ]; then
        rm -rf -- "$staged_source" || status=1
    fi
    rm -rf -- "$work_dir" || status=1
    exit "$status"
}

stage_inputs() {
    local entry
    local inputs=(Makefile epc_sim platform setup_files vendor utils docs)

    # A pre-existing staging directory belongs to another build or the user.
    mkdir -p -- "$ukama_root/nodes/apps"
    if ! mkdir -m 0700 -- "$staged_source"; then
        fail "Cannot create source staging directory: $staged_source"
    fi
    owns_source=yes
    for entry in tests LICENSE LICENSE.txt LICENSE.md COPYING NOTICE; do
        if [ -e "$epc_checkout/$entry" ]; then
            inputs+=("$entry")
        fi
    done

    # Stream the build inputs from the private checkout into nodes/apps/epc.
    tar -C "$epc_checkout" --exclude=.git --exclude=__pycache__ \
        --exclude='.com-epc.*' --exclude='.com-build.*' \
        -cf - -- "${inputs[@]}" |
        tar -C "$staged_source" -xf -
}

build_epc() {
    export UKAMA_APP_VERSION="$version"
    make -C "$staged_source" build MODE=container
    make -C "$staged_source" package MODE=container

    if [ ! -s "$epc_package/SHA256SUMS" ]; then
        fail "Missing EPC package checksums in $epc_package"
    fi
    (cd "$epc_package" && sha256sum --check --quiet SHA256SUMS)

    printf '%s\n' "$version" > "$work_dir/expected-version"
    if ! cmp -s "$epc_package/VERSION" "$work_dir/expected-version"; then
        fail "EPC package VERSION does not match $version"
    fi
}

assemble_runtime() {
    local entry
    mkdir -p "$payload_dir/conf" "$payload_dir/config" "$payload_dir/scripts"

    # conf/ holds the COM config. config/ holds EPC's own runtime tables.
    install -m 0600 -- "$runtime_config" "$payload_dir$config_target"
    cp -a -- "$epc_package"/config/*.conf "$payload_dir/config/"
    for entry in VERSION bin lib build-info.txt notices; do
        cp -a -- "$epc_package/$entry" "$payload_dir/"
    done
    for entry in run.sh common.sh check-package.sh; do
        install -m 0755 "$epc_package/scripts/$entry" "$payload_dir/scripts/"
    done
    install -m 0644 "$ukama_root/nodes/configs/apps/epc/node.env" \
        "$payload_dir/scripts/node.env"
}

pack_runtime() (
    # Hash relative paths. Keep the checksum file outside the tree until done.
    cd "$payload_dir"
    find . -type f -print0 |
        sort -z |
        xargs -0 sha256sum > "$work_dir/SHA256SUMS"
    mv -- "$work_dir/SHA256SUMS" SHA256SUMS

    cd "$work_dir"
    "$builder/scripts/make-app.sh" pack "$work_dir" "$app_name.tar.gz" \
        "$app_name" 0
)

verify_and_publish() {
    if ! com_unpack_package "$archive" "$work_dir/unpacked"; then
        fail "Cannot unpack $archive"
    fi
    if [ "$COM_TOP" != "$app_name" ] || [ "$COM_VERSION" != "$version" ]; then
        fail "Unexpected package name or version in $archive"
    fi
    if ! com_epc_payload "$COM_PAYLOAD"; then
        fail "Invalid EPC runtime in $archive"
    fi
    cmp -- "$runtime_config" "$COM_PAYLOAD$config_target"
    mv -fT -- "$archive" "$output_archive"
    echo "Built $output_archive ($app_name)"
}

main() {
    read_arguments "$@"
    read_recipe
    prepare_workspace
    stage_inputs
    build_epc
    assemble_runtime
    pack_runtime
    verify_and_publish
}

main "$@"
