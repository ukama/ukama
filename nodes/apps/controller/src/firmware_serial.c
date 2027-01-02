/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Victron VE.Direct BlueSolar/SmartSolar HEX protocol, revision 18.
 * Only the sampler calls this code. There are no SET or boot commands. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "firmware_serial.h"
#include "time_util.h"

#define HEX_PING_REPLY 5
#define HEX_GET        7
#define HEX_SUM        0x55
#define HEX_TIMEOUT_MS 1500
#define HEX_BUDGET_MS  6000

static bool same_device(int fd, const struct stat *other) {

    struct stat active = {0};

    return fstat(fd, &active) == 0 && S_ISCHR(active.st_mode) &&
           active.st_dev == other->st_dev && active.st_ino == other->st_ino &&
           active.st_rdev == other->st_rdev;
}

bool firmware_serial_connected(int fd, const char *port) {

    struct pollfd check = {.fd = fd};
    struct stat path = {0};

    return port && stat(port, &path) == 0 && same_device(fd, &path) &&
           poll(&check, 1, 0) == 0;
}

static int nibble(char digit) {

    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    if (digit >= 'A' && digit <= 'F') {
        return digit - 'A' + 10;
    }
    return -1;
}

/* The command is a single hex digit. The remaining bytes are little-endian. */
static int decode_reply(const char *line, size_t length, uint16_t reg,
                        unsigned width, uint16_t *value) {

    uint8_t bytes[6] = {0};
    unsigned command = reg ? HEX_GET : HEX_PING_REPLY;
    unsigned offset = reg ? 3 : 0;
    unsigned count = offset + width + 1;
    uint8_t sum = command;
    unsigned i = 0;
    int high = 0;
    int low = 0;

    if (length != 1 + count * 2 || nibble(line[0]) != (int)command) {
        return -1;
    }
    for (i = 0; i < count; i++) {
        high = nibble(line[1 + 2 * i]);
        low = nibble(line[2 + 2 * i]);
        if (high < 0 || low < 0) {
            return -1;
        }
        bytes[i] = (uint8_t)((high << 4) | low);
        sum += bytes[i];
    }

    if (sum != HEX_SUM) {
        return -1;
    }
    if (reg && ((bytes[0] | (bytes[1] << 8)) != reg || bytes[2] != 0)) {
        return -1;
    }

    *value = bytes[offset];
    if (width == 2) {
        *value |= (uint16_t)bytes[offset + 1] << 8;
    }
    return 0;
}

static int query_register(int fd, int writer, int stopFd, uint64_t deadline,
                          uint16_t reg, unsigned width, uint16_t *value) {

    struct pollfd ports[] = {
        {.fd = fd, .events = POLLIN},
        {.fd = stopFd, .events = POLLIN}
    };
    char request[16] = {0};
    char reply[16] = {0};
    uint64_t nowMs = time_monotonic_ms();
    uint8_t low = reg & 0xff;
    uint8_t high = reg >> 8;
    uint8_t check = HEX_SUM - HEX_GET - low - high;
    int length = 0;
    int ready = 0;
    size_t used = 0;
    bool reading = false;
    char byte = 0;

    if (nowMs >= deadline) {
        return -1;
    }
    if (deadline - nowMs > HEX_TIMEOUT_MS) {
        deadline = nowMs + HEX_TIMEOUT_MS;
    }

    if (reg) {
        length = snprintf(request, sizeof(request), ":7%02X%02X00%02X\n",
                          low, high, check);
    } else {
        length = snprintf(request, sizeof(request), ":154\n");
    }
    if (write(writer, request, length) != length) {
        return -1;
    }

    /* Consume only the reply. A TEXT block can start in the same read. */
    while ((nowMs = time_monotonic_ms()) < deadline) {
        ready = poll(ports, 2, (int)(deadline - nowMs));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0 || ports[1].revents || ports[0].revents != POLLIN ||
            read(fd, &byte, 1) != 1) {
            return -1;
        }

        if (byte == ':') {
            used = 0;
            reading = true;
        } else if (!reading) {
            continue;
        } else if (byte == '\n') {
            if (used && reply[0] == 'A') {
                reading = false;
                continue;
            }
            return decode_reply(reply, used, reg, width, value);
        } else if (used < sizeof(reply)) {
            reply[used++] = byte;
        } else {
            reading = false;
        }
    }
    return -1;
}

static bool application_version(const char *version, uint16_t reply) {

    char expected[5] = {0};
    size_t length = strlen(version);

    if ((reply & 0xc000) != 0x4000 || (length != 3 && length != 4) ||
        strspn(version, "0123456789") != length) {
        return false;
    }
    snprintf(expected, sizeof(expected), "%04X", reply & 0x3fff);
    if (length == 3) {
        return expected[0] == '0' && !strcmp(expected + 1, version);
    }
    return !strcmp(expected, version);
}

static int read_settings(int fd, int writer, int stopFd,
                         FirmwareSettings *settings) {

    uint16_t operationalV = 0;
    uint64_t deadline = time_monotonic_ms() + HEX_BUDGET_MS;
    size_t i = 0;
    struct {
        uint16_t reg;
        unsigned width;
        uint16_t *value;
    } fields[] = {
        {0xEDEA, 1, &settings->nominalV},
        {0xEDEF, 1, &operationalV},
        {0xEDF1, 1, &settings->batteryType},
        {0xEDF7, 2, &settings->absorptionCv},
        {0xEDF6, 2, &settings->floatCv},
        {0xEDF0, 2, &settings->maxCurrentDa},
        {0xEDFD, 1, &settings->equalizationDays},
        {0x0200, 1, &settings->deviceMode},
        {0x200E, 1, &settings->networkMode}
    };

    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        if (query_register(fd, writer, stopFd, deadline, fields[i].reg,
                           fields[i].width, fields[i].value) != 0) {
            return -1;
        }
    }

    /* A charger in AUTO cannot establish a fixed system voltage. */
    if (!settings->nominalV || settings->nominalV != operationalV) {
        return -1;
    }
    return 0;
}

int firmware_serial_query(int fd, const char *port, int stopFd,
                          const char *version, FirmwareSettings *settings) {

    int writer = -1;
    int result = -1;
    uint16_t reply = 0;
    uint64_t deadline = time_monotonic_ms() + HEX_TIMEOUT_MS;
    struct stat device = {0};

    if (!version || !firmware_serial_connected(fd, port)) {
        return -1;
    }

    /* Keep the original, locked, read-only fd as the only serial reader. */
    writer = open(port, O_WRONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (writer < 0) {
        return -1;
    }
    if (fstat(writer, &device) == 0 && same_device(fd, &device) &&
        tcflush(fd, TCIFLUSH) == 0) {
        if (settings) {
            result = read_settings(fd, writer, stopFd, settings);
        } else if (query_register(fd, writer, stopFd, deadline, 0, 2, &reply) == 0 &&
                   application_version(version, reply)) {
            result = 0;
        }
    }

    close(writer);
    return result;
}
