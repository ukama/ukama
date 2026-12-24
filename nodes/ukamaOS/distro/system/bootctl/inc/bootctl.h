/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef UKAMA_BOOTCTL_H
#define UKAMA_BOOTCTL_H

#include <stdint.h>

#define BOOT_ATTEMPTS 2

typedef enum {
    BOOT_RECOVERY = 0,
    BOOT_READY,
    BOOT_NORMAL,
    BOOT_REQUESTED,
    BOOT_ARMED,
    BOOT_TRIAL,
    BOOT_CONFIRMED
} BootMode;

typedef struct {
    BootMode mode;
    unsigned tries;             /* Remaining A attempts, excluding this boot. */
    uint64_t generation;
    uint64_t repair;
    char bootId[65];
    char release[129];
    char reason[65];
    char board[8];
    char current;               /* A, B or '-' before the first selection. */
    char next;
} BootState;

/* Return 0 on success or -1 with errno set. No call reboots the board. */
int bootctl_status(BootState *state);

/* Called from production A. Confirmation verifies the running release. */
int bootctl_confirm(void);
int bootctl_recovery(const char *reason);

/* B grants a single boot to a verified repair with an increasing ID. */
int bootctl_trial(const char *release, uint64_t repairId);

/* Factory only. Refuses to replace an existing or damaged record. */
int bootctl_init(const char *release);

#endif
