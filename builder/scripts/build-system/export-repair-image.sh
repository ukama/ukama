#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Export a clean builder image before per-node provisioning. Never flash a
# factory disk image over A. DEV06 verifies the size and digest of P2 alone.
set -euo pipefail
export LC_ALL=C

fail() {
    echo "Repair export: $*" >&2
    exit 1
}

if [ "$#" -ne 2 ]; then
    fail "Usage: $0 FACTORY.img NEW_OUTPUT_DIRECTORY"
fi
[ -f "$1" ] || fail "Expected a regular image file"
[ ! -e "$2" ] && [ ! -L "$2" ] || fail "Output already exists"

image=$(realpath -e "$1")
out=$(realpath -m "$2")
temp=$(mktemp -d "$(dirname "$out")/.repair.XXXXXXXX")
trap 'rm -rf -- "$temp"' EXIT

sfdisk --json "$image" >"$temp/layout"
range=$(jq -er '
    .partitiontable | select(.label == "dos" and .sectorsize == 512) |
    .partitions | select(.[1].type == "83") |
    select(length == 3 or (length == 4 and .[3].type == "82" and
        .[2].start + .[2].size <= .[3].start)) |
    select(.[0].start + .[0].size <= .[1].start) |
    select(.[1].start + .[1].size <= .[2].start) |
    [.[1].start, .[1].size, .[-1].start + .[-1].size] | @tsv
' "$temp/layout") || fail "Expected a B/A/DATA image"
read -r sector count end <<<"$range"
bytes=$((count * 512))
[ "$bytes" -gt 0 ] || fail "Empty production partition"
[ "$((end * 512))" -le "$(stat -c %s "$image")" ] || fail "Truncated disk"

cd "$temp"
rm layout
dd if="$image" of=A.img bs=4M iflag=skip_bytes,count_bytes \
    skip="$((sector * 512))" count="$bytes" conv=sparse,fsync status=none
[ "$(stat -c %s A.img)" -eq "$bytes" ] || fail "Truncated A"
[ "$(blkid -p -s TYPE -o value A.img)" = ext4 ] || fail "Expected ext4"
[ "$(blkid -p -s LABEL -o value A.img)" = UKAMA_A ] || fail "Wrong label"
e2fsck -fn A.img

board=$(debugfs -R 'cat /etc/ukama/board' A.img)
release=$(debugfs -R 'cat /etc/ukama/release-id' A.img)
case "$board" in
    com|cnode|anode) ;;
    *) fail "Missing or invalid board" ;;
esac
if [[ ! $release =~ ^[a-zA-Z0-9_+][a-zA-Z0-9_.+-]{0,126}$ ]]; then
    fail "Missing or invalid release ID"
fi
digest=$(sha256sum A.img)
jq -n --arg board "$board" --arg release "$release" \
    --arg sha256 "${digest%% *}" --argjson size "$bytes" \
    '{board:$board, kind:"image", release:$release, size:$size,
      sha256:$sha256}' > A.json

# Publish the payload and its metadata together. DEV07 signs per-node jobs.
mv -Tn -- "$temp" "$out"
[ ! -d "$temp" ] || fail "Output appeared during export"
trap - EXIT
echo "Repair image and metadata exported to $out"
