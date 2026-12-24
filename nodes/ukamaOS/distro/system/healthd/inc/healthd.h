/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef HEALTHD_H
#define HEALTHD_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include "bootctl.h"
#include "watchdog.h"
#include "settings.h"

#if HEALTH_POLL_SEC < 1 || HEALTH_STABLE_SEC < 1 || HEALTH_STOP_SEC < 1 || \
    HEALTH_MAX_RESTARTS < 1 || HEALTH_MAX_RESETS < 1 || \
    HEALTH_RESET_SEC < 1 || HEALTH_WINDOW_SEC < 1
#error Invalid healthd timing or retry limit
#endif

#if HEALTH_START_SEC <= HEALTH_POLL_SEC || \
    HEALTH_STALL_SEC <= HEALTH_POLL_SEC || \
    HEALTH_RESTART_SEC <= HEALTH_POLL_SEC || \
    HEALTH_BOOT_SEC <= HEALTH_STABLE_SEC + HEALTH_POLL_SEC
#error Allow time to observe local progress before each deadline
#endif

typedef enum {
    PROBE_DOWN,
    PROBE_LEGACY,
    PROBE_INVALID,
    PROBE_OK
} ProbeResult;

/* these fields under starterd in GET /v1/status.
 * Progress comes from the supervisor. Only report a repair ID after
 * the original local fault has been checked on repaired A.
 */
typedef struct {
    uint64_t progress;
    uint64_t repair;
    pid_t pid;
    bool ready;
    bool recovery;
    char reason[65];
} Sample;

typedef struct {
    BootState boot;
    unsigned resets;
    unsigned restarts;
} Platform;

typedef struct {
    Watchdog wd;
    Platform platform;
    unsigned port;
    bool active;
    bool rescue;
} Health;

typedef enum {
    LOAD_BOOT,
    CONFIRM_A,
    REQUEST_B,
    CLEAR_HISTORY,
    RESTART_SERVICE,
    REBOOT_BOARD
} Action;

bool starter_peer(pid_t pid, unsigned port);
int probe_init(Health *health);
ProbeResult probe(Health *health, Sample *sample);
int history_load(Platform *platform, int bootStatus);
int history_save(const Platform *platform);
int control(Health *health, Action action, const char *reason);
int monitor(Health *health, bool once);
uint64_t clock_ms(void);
bool stopping(void);
int tick(Health *health);

#endif
