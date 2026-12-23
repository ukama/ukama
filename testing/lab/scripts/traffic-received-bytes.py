#!/usr/bin/env python3
# Copyright (c) 2026-present, Ukama Inc. MPL-2.0.

import json
import re
import sys

CLIENT_PORT = re.compile(r'local \S+ port (\d+) connected to')


def client_port(client_log):
    for line in client_log.splitlines():
        match = CLIENT_PORT.search(line)
        if match:
            return int(match.group(1))
    return None


def received_bytes(client_log, server_log):
    port = client_port(client_log)
    if port is None:
        return 0

    sockets = set()
    total = 0
    for line in server_log.splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if not isinstance(event, dict):
            continue
        data = event.get('data') or {}
        if event.get('event') == 'start':
            sockets = {c['socket'] for c in data.get('connected', [])
                       if c.get('remote_port') == port}
        elif event.get('event') == 'interval' and sockets:
            total += sum(s.get('bytes', 0) for s in data.get('streams', [])
                         if s.get('socket') in sockets)
    return total


def main(argv):
    if len(argv) != 3:
        print(f'usage: {argv[0]} <client-log> <server-log>', file=sys.stderr)
        return 2
    with open(argv[1], encoding='utf-8', errors='replace') as client, \
            open(argv[2], encoding='utf-8', errors='replace') as server:
        print(received_bytes(client.read(), server.read()))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
