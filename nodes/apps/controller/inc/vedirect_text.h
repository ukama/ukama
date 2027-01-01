/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef VEDIRECT_TEXT_H
#define VEDIRECT_TEXT_H

#include <stddef.h>
#include <stdint.h>

#define VICTRON_MAX_LABEL_LEN   16
#define VICTRON_MAX_VALUE_LEN   64
#define VICTRON_MAX_FIELDS      32
#define VICTRON_RX_SIZE         1024

typedef enum {
    VE_FRAME_OK     =  0,
    VE_MORE         =  1,
    VE_INVALID      = -1,
    VE_TIMEOUT      = -2,
    VE_DISCONNECTED = -3,
    VE_STOPPED      = -4
} VeDirectResult;

typedef struct {
    char label[VICTRON_MAX_LABEL_LEN];
    char value[VICTRON_MAX_VALUE_LEN];
} VeDirectField;

typedef struct {
    uint8_t  bytes[VICTRON_RX_SIZE];
    size_t   used;
    uint32_t checksumErrors;
    uint32_t parseErrors;
} VeDirectStream;

/* Zero-initialize once per connection. Supply VICTRON_MAX_FIELDS entries. */
VeDirectResult vedirect_next(VeDirectStream *stream, VeDirectField *fields,
                             int *fieldCount);
VeDirectResult vedirect_read_until(VeDirectStream *stream, int fd, int timeoutMs,
                                   VeDirectField *fields, int *fieldCount,
                                   int stopFd, int delayMs);
VeDirectResult vedirect_read(VeDirectStream *stream, int fd, int timeoutMs,
                             VeDirectField *fields, int *fieldCount);

#endif /* VEDIRECT_TEXT_H */
