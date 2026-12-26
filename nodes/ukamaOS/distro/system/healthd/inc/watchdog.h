/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef HEALTHD_WATCHDOG_H
#define HEALTHD_WATCHDOG_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct Watchdog {
    int fd;
    unsigned timeout;
    int bootStatus;             /* Driver flags, or -1 when unavailable. */
    pid_t owner;
    uint64_t lastFeed;
    bool active;
} Watchdog;

/* Start once on a zeroed handle. Supply a device with inherited = -1,
 * or NULL with an open watchdog descriptor. Zero keeps the driver timeout.
 */
int watchdog_start(Watchdog *wd, const char *device, int inherited,
                   unsigned timeout);

/* Only the supervisor feeds. A missed deadline permanently stops feeding. */
int watchdog_feed(Watchdog *wd);

#endif
