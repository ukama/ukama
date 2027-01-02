/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef FIRMWARE_SERIAL_H
#define FIRMWARE_SERIAL_H

#include <stdint.h>
#include <stdbool.h>

/* Raw Victron units. Use whole register values for exact comparisons. */
typedef struct {
    uint16_t nominalV;
    uint16_t batteryType;
    uint16_t absorptionCv;
    uint16_t floatCv;
    uint16_t maxCurrentDa;
    uint16_t equalizationDays;
    uint16_t deviceMode;
    uint16_t networkMode;
} FirmwareSettings;

/* Internal to the sampler. A NULL settings pointer requests Ping only. */
bool firmware_serial_connected(int fd, const char *port);
int firmware_serial_query(int fd, const char *port, int stopFd,
                          const char *version, FirmwareSettings *settings);

#endif /* FIRMWARE_SERIAL_H */
