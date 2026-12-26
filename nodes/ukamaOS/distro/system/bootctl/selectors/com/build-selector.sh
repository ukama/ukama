#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

set -eu

usage() {
    cat <<'HELP'
Usage: build-selector.sh NEW_OUTPUT_DIR
Supply COM_B_UUID (P1 FAT ESP), COM_A_UUID (P2 ext4) and COM_DATA_UUID
(P3 ext4). Use filesystem UUIDs, not partition GUIDs.

COM_A_KERNEL and COM_B_KERNEL default to /boot/vmlinuz on each root.
COM_A_INITRD and COM_B_INITRD default to /boot/initrd.img. B must contain
a self-contained recovery initramfs. COM_GRUBENV defaults to /boot/grubenv
on P3. Set COM_B_INIT to override the /init recovery entry point.

GRUB_SCRIPT_CHECK and GRUB_MKSTANDALONE override the host tool names.
The output directory contains grub.cfg and the unsigned BOOTX64.EFI
for EFI/BOOT on P1. No partition is modified.

Factory only, on a blank mounted DATA partition:
  mkdir -m 0700 "$DATA/boot"
  grub-editenv "$DATA/boot/grubenv" create
  chmod 0600 "$DATA/boot/grubenv"
  bootctl init RELEASE
Run bootctl in the COM environment with DATA at the configured mount.
HELP
}

fail() {
    echo "COM: $*" >&2
    exit 1
}

validate_ids() {
    local ext='^[[:xdigit:]]{8}(-[[:xdigit:]]{4}){3}-[[:xdigit:]]{12}$'
    local fat='^[[:xdigit:]]{4}-[[:xdigit:]]{4}$'

    [[ ${COM_B_UUID:-} =~ $fat ]] || fail "invalid COM_B_UUID"
    [[ ${COM_A_UUID:-} =~ $ext ]] || fail "invalid COM_A_UUID"
    [[ ${COM_DATA_UUID:-} =~ $ext ]] || fail "invalid COM_DATA_UUID"
    if [[ ${COM_A_UUID,,} == "${COM_DATA_UUID,,}" ]]; then
        fail "A and DATA have the same UUID"
    fi
}

validate_path() {
    local path="$1"

    [[ $path =~ ^(/[a-zA-Z0-9_.+-]+)+$ ]] || fail "invalid path: $path"
    case "$path/" in
        */../*|*/./*) fail "invalid path: $path" ;;
    esac
}

render() {
    local template="$1"
    local a_kernel="${COM_A_KERNEL:-/boot/vmlinuz}"
    local a_initrd="${COM_A_INITRD:-/boot/initrd.img}"
    local b_kernel="${COM_B_KERNEL:-/boot/vmlinuz}"
    local b_initrd="${COM_B_INITRD:-/boot/initrd.img}"
    local b_init="${COM_B_INIT:-/init}"
    local grubenv="${COM_GRUBENV:-/boot/grubenv}"

    validate_path "$a_kernel"
    validate_path "$a_initrd"
    validate_path "$b_kernel"
    validate_path "$b_initrd"
    validate_path "$b_init"
    validate_path "$grubenv"

    sed -e "s/@A_UUID@/$COM_A_UUID/" \
        -e "s/@B_UUID@/$COM_B_UUID/" \
        -e "s/@DATA_UUID@/$COM_DATA_UUID/" \
        -e "s|@A_KERNEL@|$a_kernel|" \
        -e "s|@A_INITRD@|$a_initrd|" \
        -e "s|@B_KERNEL@|$b_kernel|" \
        -e "s|@B_INITRD@|$b_initrd|" \
        -e "s|@B_INIT@|$b_init|" \
        -e "s|@GRUBENV@|$grubenv|" "$template"
}

build() {
    local out="$1"
    local dir=""
    local check="${GRUB_SCRIPT_CHECK:-grub-script-check}"
    local make_efi="${GRUB_MKSTANDALONE:-grub-mkstandalone}"
    local modules="part_gpt part_msdos fat ext2 normal linux boot test"

    dir=$(dirname -- "$0")
    modules+=" search search_fs_uuid loadenv regexp halt"
    validate_ids
    mkdir -- "$out"
    render "$dir/grub.cfg.in" > "$out/grub.cfg"
    "$check" "$out/grub.cfg"
    "$make_efi" -O x86_64-efi --modules="$modules" -o "$out/boot.efi" \
        "boot/grub/grub.cfg=$out/grub.cfg"
    [[ -s "$out/boot.efi" ]] || fail "empty EFI output"
    mv -- "$out/boot.efi" "$out/BOOTX64.EFI"
}

if [[ ${1:-} == --help ]]; then
    usage
    exit 0
fi
[[ $# == 1 ]] || fail "use --help for build inputs"
build "$1"
