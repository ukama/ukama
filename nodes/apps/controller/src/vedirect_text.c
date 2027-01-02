/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#include "time_util.h"
#include "vedirect_text.h"

/* The byte immediately after this marker is binary, including NUL, CR or LF. */
static const char checksumLabel[] = "\r\nChecksum\t";

static void consume(VeDirectStream *stream, size_t count) {

    stream->used -= count;
    memmove(stream->bytes, stream->bytes + count, stream->used);
}

/* Preserve a final CR in case the next read starts with LF. */
static void resync(VeDirectStream *stream) {

    size_t pos = 1;

    while (pos < stream->used) {
        if (stream->bytes[pos] == '\r' &&
            (pos + 1 == stream->used || stream->bytes[pos + 1] == '\n')) {
            break;
        }
        pos++;
    }

    consume(stream, pos);
    stream->parseErrors++;
}

static bool copy_field(VeDirectField *field, const uint8_t *line, size_t len) {

    const uint8_t *tab = memchr(line, '\t', len);
    size_t labelLen = 0;
    size_t valueLen = 0;
    size_t i = 0;

    if (!tab || tab == line) {
        return false;
    }

    labelLen = (size_t)(tab - line);
    valueLen = len - labelLen - 1;
    if (labelLen >= sizeof(field->label) || valueLen >= sizeof(field->value)) {
        return false;
    }

    for (i = 0; i < len; i++) {
        if (i != labelLen && (line[i] < 0x20 || line[i] > 0x7e)) {
            return false;
        }
    }

    memcpy(field->label, line, labelLen);
    field->label[labelLen] = '\0';
    memcpy(field->value, tab + 1, valueLen);
    field->value[valueLen] = '\0';

    return true;
}

static int parse_fields(const uint8_t *bytes, size_t len,
                        VeDirectField *fields) {

    size_t pos = 0;
    size_t start = 0;
    int count = 0;
    int i = 0;

    while (pos < len) {
        if (count == VICTRON_MAX_FIELDS || len - pos < 4 ||
            bytes[pos] != '\r' || bytes[pos + 1] != '\n') {
            return 0;
        }

        start = pos + 2;
        pos = start;
        while (pos < len && bytes[pos] != '\r') {
            pos++;
        }

        if (!copy_field(&fields[count], bytes + start, pos - start)) {
            return 0;
        }

        for (i = 0; i < count; i++) {
            if (strcmp(fields[i].label, fields[count].label) == 0) {
                return 0;
            }
        }
        count++;
    }

    return count;
}

VeDirectResult vedirect_next(VeDirectStream *stream, VeDirectField *fields,
                             int *fieldCount) {

    const uint8_t *bytes = stream->bytes;
    const size_t markerLen = sizeof(checksumLabel) - 1;
    size_t pos = 0;
    size_t end = 0;
    size_t i = 0;
    uint8_t sum = 0;

    *fieldCount = 0;
    if (stream->used < 2) {
        return VE_MORE;
    }

    /* A blank line between blocks is noise, not part of the checksum. */
    if (bytes[0] != '\r' || bytes[1] != '\n' ||
        (stream->used > 2 && bytes[2] == '\r')) {
        resync(stream);
        return VE_INVALID;
    }

    /* Require one binary byte after the complete marker. */
    for (pos = 0; pos + markerLen < stream->used; pos++) {
        if (memcmp(bytes + pos, checksumLabel, markerLen) == 0) {
            end = pos + markerLen + 1;
            break;
        }
    }

    if (!end) {
        if (stream->used == sizeof(stream->bytes)) {
            resync(stream);
            return VE_INVALID;
        }
        return VE_MORE;
    }

    for (i = 0; i < end; i++) {
        sum += bytes[i];
    }

    if (sum != 0) {
        /* A missing checksum can leave the next frame's CR in its place. */
        if (bytes[end - 1] == '\r') {
            end--;
        }
        consume(stream, end);
        stream->checksumErrors++;
        return VE_INVALID;
    }

    *fieldCount = parse_fields(bytes, pos, fields);
    consume(stream, end);

    if (!*fieldCount) {
        stream->parseErrors++;
        return VE_INVALID;
    }

    return VE_FRAME_OK;
}

VeDirectResult vedirect_read_until(VeDirectStream *stream, int fd, int timeoutMs,
                                   VeDirectField *fields, int *fieldCount,
                                   int stopFd, int delayMs) {

    struct pollfd ports[] = {
        {.fd = fd, .events = POLLIN},
        {.fd = stopFd, .events = POLLIN}
    };
    uint64_t now = 0;
    uint64_t deadline = 0;
    VeDirectResult result = VE_MORE;
    bool invalid = false;
    ssize_t bytesRead = 0;
    int ready = 0;

    if (fd < 0) {
        *fieldCount = 0;
        return VE_DISCONNECTED;
    }

    /* Wait for the next sample, waking on hangup even if a second block
     * is already buffered. A zero delay still checks the serial session. */
    if (stopFd >= 0) {
        ports[0].events = 0;
        do {
            ready = poll(ports, 2, delayMs);
        } while (ready < 0 && errno == EINTR);
        if (ready > 0 && ports[1].revents) {
            return VE_STOPPED;
        }
        if (ready < 0 || ports[0].revents) {
            return VE_DISCONNECTED;
        }
        ports[0].events = POLLIN;
    }

    deadline = time_monotonic_ms();
    if (timeoutMs > 0) {
        deadline += (uint64_t)timeoutMs;
    }

    for (;;) {
        /* Drain complete blocks before waiting for another serial byte. */
        result = vedirect_next(stream, fields, fieldCount);
        if (result == VE_FRAME_OK) {
            return result;
        }
        if (result == VE_INVALID) {
            invalid = true;
            continue;
        }

        now = time_monotonic_ms();
        if (now >= deadline) {
            return invalid ? VE_INVALID : VE_TIMEOUT;
        }

        ready = poll(ports, 2, (int)(deadline - now));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready == 0) {
            return invalid ? VE_INVALID : VE_TIMEOUT;
        }
        if (ready > 0 && ports[1].revents) {
            return VE_STOPPED;
        }
        if (ready < 0 || (ports[0].revents & (POLLHUP | POLLERR | POLLNVAL)) ||
            !(ports[0].revents & POLLIN)) {
            return VE_DISCONNECTED;
        }

        bytesRead = read(fd, stream->bytes + stream->used,
                         sizeof(stream->bytes) - stream->used);
        if (bytesRead < 0 && (errno == EAGAIN || errno == EINTR)) {
            continue;
        }
        if (bytesRead <= 0) {
            return VE_DISCONNECTED;
        }

        stream->used += (size_t)bytesRead;
    }
}

VeDirectResult vedirect_read(VeDirectStream *stream, int fd, int timeoutMs,
                             VeDirectField *fields, int *fieldCount) {

    return vedirect_read_until(stream, fd, timeoutMs, fields, fieldCount, -1, 0);
}
