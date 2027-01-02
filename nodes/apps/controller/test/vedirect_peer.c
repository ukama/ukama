/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "peer.h"

void require(bool ok, const char *what) {

    if (!ok) {
        fprintf(stderr, "FAIL  %s\n", what);
        exit(1);
    }
}

void check(bool ok, const char *what) {

    require(ok, what);
    printf("PASS  %s\n", what);
}

int open_peer(VictronCtx *ctx) {

    int master = -1;
    int slave = -1;
    char path[128] = {0};

    require(openpty(&master, &slave, path, NULL, NULL) == 0, "openpty");
    require(victron_open(ctx, path, 19200) == 0, "victron_open");
    close(slave);

    return master;
}

/* Build the checksum independently of the production decoder. */
size_t make_frame(char *dst, size_t capacity, const char *fields) {

    int len = 0;
    int i = 0;
    uint8_t sum = 0;

    len = snprintf(dst, capacity, "%s\r\nChecksum\t", fields);
    require(len > 0 && (size_t)len < capacity, "Frame size");

    for (i = 0; i < len; i++) {
        sum += (uint8_t)dst[i];
    }

    dst[len] = (char)(0 - sum);
    return (size_t)len + 1;
}

void send_bytes(int fd, const char *bytes, size_t length) {

    require(write(fd, bytes, length) == (ssize_t)length, "PTY write");
}

void sample(int fd, VictronCtx *ctx, ControllerData *out,
                   const char *fields) {

    send_frame(fd, fields);
    require(victron_read_data(ctx, out) == VE_FRAME_OK, "Read sample");
}

/* A persistent name can point at a different PTY after a reconnect. */
int plug_peer(const char *link) {

    int master = -1;
    int slave = -1;
    char path[128] = {0};

    require(openpty(&master, &slave, path, NULL, NULL) == 0, "openpty");
    close(slave);
    require(symlink(path, link) == 0, "Create temporary serial link");

    return master;
}

void send_frame(int fd, const char *fields) {

    char frame[512] = {0};
    size_t length = make_frame(frame, sizeof(frame), fields);

    send_bytes(fd, frame, length);
}
