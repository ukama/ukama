/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vedirect_text.h"

/* Fixed, independently checksummed wire samples include binary last bytes. */
#define WIRE(id, sum) "\r\nV\t51234\r\nSER#\t" id "\r\nChecksum\t" sum
#define SAMPLE        WIRE("1ay", "\x00")
#define SAMPLE_SIZE   (sizeof(SAMPLE) - 1)

static void check(bool ok, int line) {

    if (!ok) {
        fprintf(stderr, "FAIL  VE.Direct stream at line %d\n", line);
        exit(1);
    }
}

#define CHECK(test) check((test), __LINE__)

static void append(VeDirectStream *stream, const char *bytes, size_t len) {

    CHECK(len <= sizeof(stream->bytes) - stream->used);
    memcpy(stream->bytes + stream->used, bytes, len);
    stream->used += len;
}

static void check_split(const char *bytes, size_t len, const char *serial) {

    VeDirectStream stream = {0};
    VeDirectField fields[VICTRON_MAX_FIELDS] = {0};
    int count = 0;
    size_t split = 0;

    for (split = 0; split < len; split++) {
        append(&stream, bytes, split);
        CHECK(vedirect_next(&stream, fields, &count) == VE_MORE);
        CHECK(count == 0 && stream.used == split);

        append(&stream, bytes + split, len - split);
        CHECK(vedirect_next(&stream, fields, &count) == VE_FRAME_OK);
        CHECK(count == 2 && stream.used == 0);
        CHECK(strcmp(fields[0].label, "V") == 0);
        CHECK(strcmp(fields[0].value, "51234") == 0);
        CHECK(strcmp(fields[1].label, "SER#") == 0);
        CHECK(strcmp(fields[1].value, serial) == 0);
    }
}

static void test_splits(void) {

    check_split(SAMPLE, SAMPLE_SIZE, "1ay");
    check_split(WIRE("1ap", "\x09"), SAMPLE_SIZE, "1ap");
    check_split(WIRE("1ao", "\x0a"), SAMPLE_SIZE, "1ao");
    check_split(WIRE("1al", "\x0d"), SAMPLE_SIZE, "1al");
    check_split(WIRE("1az", "\xff"), SAMPLE_SIZE, "1az");
    puts("PASS  Every split point with NUL, TAB, LF, CR and 0xff checksums");
}

static void test_invalid(const char *bytes, size_t len) {

    VeDirectStream stream = {0};
    VeDirectField fields[VICTRON_MAX_FIELDS] = {0};
    int count = 0;

    append(&stream, bytes, len);
    append(&stream, SAMPLE, SAMPLE_SIZE);
    CHECK(vedirect_next(&stream, fields, &count) == VE_INVALID);
    CHECK(stream.parseErrors == 1 && stream.checksumErrors == 0);
    CHECK(count == 0 && stream.used == SAMPLE_SIZE);
    CHECK(vedirect_next(&stream, fields, &count) == VE_FRAME_OK);
    CHECK(count == 2 && stream.used == 0);
}

#define INVALID(bytes) test_invalid(bytes, sizeof(bytes) - 1)

static void test_fields(void) {

    INVALID("\r\nBAD\r\nChecksum\t\xcf");
    INVALID("\r\nV\t51000\r\nV\t50000\r\nChecksum\t\xd6");
    INVALID("\r\nI\t0\x00x\r\nChecksum\t\x9c");
    INVALID("\r\nV\t1\t2\r\nChecksum\t\xcb");
    INVALID("\r\nAAAAAAAAAAAAAAAA\t0\r\nChecksum\t\x4d");
    INVALID("\r\nChecksum\t\xad");
    puts("PASS  Malformed and duplicate fields cannot consume a valid block");
}

static void test_resync(void) {

    VeDirectStream stream = {0};
    VeDirectField fields[VICTRON_MAX_FIELDS] = {0};
    int count = 0;

    append(&stream, SAMPLE, SAMPLE_SIZE - 1);
    append(&stream, SAMPLE, SAMPLE_SIZE);
    CHECK(vedirect_next(&stream, fields, &count) == VE_INVALID);
    CHECK(stream.checksumErrors == 1 && stream.used == SAMPLE_SIZE);
    CHECK(vedirect_next(&stream, fields, &count) == VE_FRAME_OK);
    CHECK(stream.used == 0);

    append(&stream, "\r\n", 2);
    memset(stream.bytes + 2, 'X', sizeof(stream.bytes) - 3);
    stream.used = sizeof(stream.bytes) - 1;
    append(&stream, "\r", 1);
    CHECK(vedirect_next(&stream, fields, &count) == VE_INVALID);
    CHECK(stream.used == 1);
    append(&stream, SAMPLE + 1, SAMPLE_SIZE - 1);
    CHECK(vedirect_next(&stream, fields, &count) == VE_FRAME_OK);
    CHECK(count == 2 && stream.used == 0);
    puts("PASS  Missing checksum and oversized input preserve the next CRLF");
}

static void test_reader(void) {

    VeDirectStream stream = {0};
    VeDirectField fields[VICTRON_MAX_FIELDS] = {0};
    const char batch[] = "garbage\r\n" WIRE("1al", "\x0d") SAMPLE;
    const char corrupt[] = WIRE("1ay", "\x01");
    int fds[2] = {-1, -1};
    int count = 0;
    int fd = -1;

    CHECK(pipe(fds) == 0);
    fd = fds[0];

    CHECK(write(fds[1], batch, sizeof(batch) - 1) == sizeof(batch) - 1);
    CHECK(vedirect_read(&stream, fd, 100, fields, &count) == VE_FRAME_OK);
    CHECK(strcmp(fields[1].value, "1al") == 0);
    CHECK(vedirect_read(&stream, fd, 0, fields, &count) == VE_FRAME_OK);
    CHECK(strcmp(fields[1].value, "1ay") == 0);
    puts("PASS  Buffered blocks drain in order without more serial input");

    CHECK(write(fds[1], SAMPLE, 5) == 5);
    CHECK(vedirect_read(&stream, fd, 10, fields, &count) == VE_TIMEOUT);
    CHECK(count == 0 && stream.used == 5);
    CHECK(write(fds[1], SAMPLE + 5, SAMPLE_SIZE - 5) == SAMPLE_SIZE - 5);
    CHECK(vedirect_read(&stream, fd, 100, fields, &count) == VE_FRAME_OK);

    CHECK(write(fds[1], corrupt, SAMPLE_SIZE) == SAMPLE_SIZE);
    CHECK(vedirect_read(&stream, fd, 10, fields, &count) == VE_INVALID);
    CHECK(count == 0 && stream.checksumErrors == 1);

    close(fds[1]);
    CHECK(vedirect_read(&stream, fd, 100, fields, &count) == VE_DISCONNECTED);
    close(fd);
    puts("PASS  Partial reads, corruption, timeout and disconnect differ");
}

int main(void) {

    test_splits();
    test_fields();
    test_resync();
    test_reader();

    return 0;
}
