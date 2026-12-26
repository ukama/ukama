#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Run on the software service host. Updates use packages already in the
# Hub or node cache. Only repairs use the local artifact directory.
set -euo pipefail
umask 077
export LC_ALL=C

fail() {
    echo "dev-operator: $*" >&2
    exit 1
}

usage() {
    echo "Set SOFTWARE_LAB_ADDR to the same IPv4:port as the backend." >&2
    echo "Usage: $0 promote APP TAG  (whole lab organization)" >&2
    echo "       $0 update NODE_ID APP TAG PACKAGE" >&2
    echo "       $0 pin NODE_ID APP TAG PACKAGE" >&2
    echo "       $0 app NODE_ID ID RELEASE SPACE APP TAG PACKAGE" >&2
    echo "       $0 image NODE_ID ID EXPORTED_DIRECTORY" >&2
    echo "       $0 status NODE_ID ID" >&2
    exit 2
}

post() {
    curl -q "${options[@]}" -H 'Content-Type: application/json' \
        --data-binary "$2" "$url$1"
    echo
}

digest() {
    local sum=""

    if [ ! -f "$1" ] || [ ! -s "$1" ]; then
        fail "Missing artifact"
    fi
    sum=$(sha256sum <"$1")
    sha=${sum%% *}
    size=$(stat -Lc %s -- "$1")
}

publish() {
    local src=$1
    local dest=$artifacts/$sha

    if [ -e "$dest" ] || [ -L "$dest" ]; then
        if [ -L "$dest" ] || [ ! -f "$dest" ] || ! cmp -s -- "$src" "$dest"; then
            fail "Unexpected artifact already in lab"
        fi
    else
        temp=$(mktemp "$artifacts/.stage.XXXXXXXX")
        cp --reflink=auto --sparse=always -- "$src" "$temp"
        chmod 0600 "$temp"
        [ "$(sha256sum <"$temp")" = "$sha  -" ] || fail "Artifact changed"
        mv -Tn "$temp" "$dest"
        [ ! -e "$temp" ] || fail "Concurrent publication. Retry."
        temp=""
    fi
}

[ "$#" -ge 3 ] || usage
cmd=$1
addr=${SOFTWARE_LAB_ADDR:-}
[[ $addr =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}:[1-9][0-9]{0,4}$ ]] || usage
port=${addr##*:}
((port <= 65535)) || fail "Invalid port"
url=http://127.0.0.1:$port
options=(-fsS --connect-timeout 5 --max-time 30 --proto '=http' --noproxy '*')
temp=""
trap 'if [ -n "$temp" ]; then rm -f -- "$temp"; fi' EXIT

if [ "$cmd" = promote ]; then
    [ "$#" -eq 3 ] || usage
    body=$(jq -cn --arg name "$2" --arg tag "$3" '{name:$name,tag:$tag}')
    post /v1/updates/promote "$body"
    exit 0
fi

node=$2
id=$3
format='^uk-[a-z]{2}[0-9]{4}-[thac]node-[a-z0-9]{2}-[a-z0-9]{4}$'
[[ $node =~ $format ]] || fail "Invalid Factory ID"
case "$node" in
    *-tnode-*|*-hnode-*) board=com ;;
    *-anode-*) board=anode ;;
    *-cnode-*) board=cnode ;;
    *) fail "Unsupported board" ;;
esac

if [ "$cmd" = pin ] || [ "$cmd" = update ]; then
    [ "$#" -eq 5 ] || usage
    digest "$5"
    body=$(jq -cn --arg node "$node" --arg name "$3" --arg tag "$4" \
        --arg sha "$sha" '{nodeId:$node,name:$name,tag:$tag,sha256:$sha}')
    post /v1/updates/digest "$body"
    if [ "$cmd" = update ]; then
        post /v1/updates/start "$(jq -c 'del(.sha256)' <<<"$body")"
    fi
    exit 0
fi

[[ $id =~ ^[1-9][0-9]{0,14}$ ]] || fail "Expected a positive repair ID"
case "$cmd" in
    status)
        [ "$#" -eq 3 ] || usage
        query="nodeId=$node&board=$board&repairId=$id"
        curl -q "${options[@]}" "$url/v1/repairs?$query"
        echo
        exit 0
        ;;
    app)
        [ "$#" -eq 8 ] || usage
        src=$8
        digest "$src"
        meta=$(jq -cn --arg release "$4" --arg space "$5" --arg app "$6" \
            --arg tag "$7" '{kind:"app",release:$release,space:$space,
                app:$app,tag:$tag}')
        ;;
    image)
        [ "$#" -eq 4 ] || usage
        src=$4/A.img
        digest "$src"
        meta=$(jq -ce --arg board "$board" --arg sha "$sha" \
            --argjson size "$size" '
                select(.board==$board and .kind=="image" and
                    .size==$size and .sha256==$sha) |
                {kind,release}' "$4/A.json") ||
            fail "Image does not match the exported repair metadata"
        ;;
    *) usage ;;
esac

artifacts=${SOFTWARE_LAB_ARTIFACTS:-$HOME/ukama-lab-artifacts}
if [[ $artifacts != /* ]] || [ ! -d "$artifacts" ] || [ -L "$artifacts" ]; then
    fail "Expected the backend artifact directory at $artifacts"
fi
publish "$src"
body=$(jq -cn --argjson job "$meta" --arg node "$node" --arg board "$board" \
    --argjson id "$id" --arg sha "$sha" --argjson size "$size" \
    --arg url "http://$addr/v1/repairs/artifacts/$sha" '
        $job + {nodeId:$node,board:$board,repairId:$id,
            sha256:$sha,size:$size,url:$url}')
post /v1/repairs "$body"
