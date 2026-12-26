/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <unistd.h>

#include "healthd.h"

#define MS(seconds) (1000ULL * (seconds))

typedef struct {
    Sample last;
    bool seen;
    uint64_t deadline;
    uint64_t stable;
    uint64_t ready;
    uint64_t bootLimit;
} Monitor;

static int wait_until(Health *health, uint64_t until) {

    uint64_t now = clock_ms();
    uint64_t delay = 0;

    while (now < until) {
        if (tick(health)) {
            return -1;
        }
        delay = until - now;
        if (delay > 500) {
            delay = 500;
        }
        usleep(delay * 1000);
        now = clock_ms();
    }
    return tick(health);
}

static int reboot_board(Health *health) {

    fprintf(stderr, "healthd: requesting reboot\n");
    if (control(health, REBOOT_BOARD, NULL)) {
        fprintf(stderr, "healthd: reboot failed, leaving watchdog armed\n");
    }

    /* Do not keep a wedged shutdown alive. */
    return -1;
}

static int recovery(Health *health, Monitor *state, const char *reason) {

    uint64_t retry = MS(HEALTH_POLL_SEC);
    bool confirmed = health->platform.boot.mode == BOOT_CONFIRMED;

    fprintf(stderr, "healthd: requesting B (%s)\n", reason);
    /* A trial already has zero tries. Keep its failure visible to B. */
    if (health->platform.boot.mode == BOOT_TRIAL) {
        return reboot_board(health);
    }
    while (control(health, REQUEST_B, reason)) {
        fprintf(stderr, "healthd: cannot verify B, deferring reboot\n");
        /* A failed write cannot extend an unconfirmed boot forever. */
        if (!confirmed && clock_ms() >= state->bootLimit) {
            return -1;
        }
        if (wait_until(health, clock_ms() + retry)) {
            return -1;
        }
        if (retry < MS(30)) {
            retry *= 2;
        }
    }

    return reboot_board(health);
}

static int start_monitor(Health *health, Monitor *state) {

    uint64_t start = clock_ms();

    state->bootLimit = start + MS(HEALTH_BOOT_SEC);
    state->deadline = start + MS(HEALTH_START_SEC);
    if (health->rescue) {
        return 0;
    }

    while (control(health, LOAD_BOOT, NULL)) {
        fprintf(stderr, "healthd: cannot validate A or load counters\n");
        if (clock_ms() >= state->bootLimit ||
            wait_until(health, clock_ms() + MS(HEALTH_POLL_SEC))) {
            return -1;
        }
    }
    if (health->platform.boot.mode == BOOT_REQUESTED) {
        return reboot_board(health);
    }
    if (health->platform.resets >= HEALTH_MAX_RESETS) {
        return recovery(health, state, "watchdog-limit");
    }

    return 0;
}

static int stalled(Health *health, Monitor *state) {

    Platform *platform = &health->platform;
    const char *service = health->rescue ? HEALTH_RECOVERY : HEALTH_STARTER;

    if (platform->restarts >= HEALTH_MAX_RESTARTS) {
        if (!health->rescue) {
            return recovery(health, state, "starter-stalled");
        }
        /* Stay in B. Retry slowly if the recovery agent cannot run. */
        fprintf(stderr, "healthd: recovery stalled, waiting in B\n");
        state->deadline = clock_ms() + MS(HEALTH_WINDOW_SEC);
        platform->restarts = HEALTH_MAX_RESTARTS - 1;
        return 0;
    }

    platform->restarts++;
    fprintf(stderr, "healthd: restarting %s (%u/%u)\n", service,
            platform->restarts, HEALTH_MAX_RESTARTS);
    if (control(health, RESTART_SERVICE, NULL)) {
        fprintf(stderr, "healthd: could not restart %s\n", service);
    }

    state->seen = false;
    state->stable = 0;
    state->ready = 0;
    state->deadline = clock_ms() + MS(HEALTH_RESTART_SEC);
    return 0;
}

static void clear_history(Health *health, Monitor *state, uint64_t now) {

    Platform *platform = &health->platform;
    uint64_t window = MS(HEALTH_WINDOW_SEC);

    if (!platform->restarts && !platform->resets) {
        return;
    }
    if (platform->resets && window < MS(HEALTH_RESET_SEC)) {
        window = MS(HEALTH_RESET_SEC);
    }
    if (now - state->stable < window) {
        return;
    }
    if (health->rescue) {
        platform->restarts = 0;
    } else if (control(health, CLEAR_HISTORY, NULL)) {
        fprintf(stderr, "healthd: cannot clear counters\n");
    }
}

static bool advancing(Monitor *state, const Sample *sample, bool rescue) {

    bool same = state->seen && state->last.pid == sample->pid;

    if (!rescue && sample->progress < state->last.progress) {
        same = false;
    }
    if (!same) {
        state->stable = 0;
        state->ready = 0;
    } else if (sample->progress == state->last.progress) {
        return false;
    }

    state->last = *sample;
    state->seen = true;
    return same;
}

static int check(Health *health, Monitor *state, ProbeResult result,
                 const Sample *sample) {

    BootState *boot = &health->platform.boot;
    uint64_t now = clock_ms();
    bool trial = boot->mode == BOOT_TRIAL;
    bool confirmed = boot->mode == BOOT_CONFIRMED;
    bool ready = sample->ready && (!trial || sample->repair == boot->repair);

    if (health->active && !health->rescue && !confirmed &&
        now >= state->bootLimit) {
        fprintf(stderr, "healthd: boot deadline expired\n");
        return reboot_board(health);
    }

    if (result != PROBE_OK) {
        state->seen = false;
        state->stable = 0;
    }
    if (!ready || sample->recovery) {
        state->ready = 0;
    }
    if (result != PROBE_OK || !advancing(state, sample, health->rescue)) {
        if (now < state->deadline) {
            return 0;
        }
        if (health->active) {
            return stalled(health, state);
        }
        fprintf(stderr, "healthd: no verified progress\n");
        state->stable = 0;
        state->deadline = now + MS(HEALTH_START_SEC);
        return 0;
    }

    state->deadline = now + MS(HEALTH_STALL_SEC);
    if (!state->stable) {
        fprintf(stderr, "healthd: local progress verified\n");
        state->stable = now;
    }
    if (!health->active) {
        return 0;
    }

    if (sample->recovery) {
        return recovery(health, state, sample->reason);
    }
    if (health->rescue || confirmed) {
        clear_history(health, state, now);
        return 0;
    }
    if (!ready) {
        return 0;
    }
    if (!state->ready) {
        state->ready = now;
    }
    if (now - state->ready < MS(HEALTH_STABLE_SEC)) {
        return 0;
    }

    if (control(health, CONFIRM_A, NULL)) {
        fprintf(stderr, "healthd: A confirmation failed\n");
    } else {
        fprintf(stderr, "healthd: A confirmed\n");
    }

    return 0;
}

int monitor(Health *health, bool once) {

    static const char *labels[] = {
        "unavailable", "legacy status", "invalid status", "status received"
    };
    Monitor state = {0};
    Sample sample = {0};
    ProbeResult result = PROBE_DOWN;
    const char *last = NULL;
    const char *target = health->rescue ? HEALTH_RECOVERY : HEALTH_STARTER;
    uint64_t next = 0;

    state.deadline = clock_ms() + MS(HEALTH_START_SEC);
    if (health->active && start_monitor(health, &state)) {
        return -1;
    }

    while (!stopping()) {
        next = clock_ms() + MS(HEALTH_POLL_SEC);
        result = probe(health, &sample);
        if (last != labels[result]) {
            last = labels[result];
            fprintf(stderr, "healthd: %s %s\n", target, last);
        }
        if (once) {
            return result == PROBE_OK || result == PROBE_LEGACY ? 0 : -1;
        }
        if (check(health, &state, result, &sample)) {
            return -1;
        }
        if (wait_until(health, next)) {
            break;
        }
    }

    return stopping() ? 0 : -1;
}
