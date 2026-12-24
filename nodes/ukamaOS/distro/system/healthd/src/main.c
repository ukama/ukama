/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "healthd.h"

static volatile sig_atomic_t stop = 0;

static void shutdown_requested(int sig) {

    stop = sig;
}

bool stopping(void) {

    return stop != 0;
}

uint64_t clock_ms(void) {

    struct timespec ts = {0};

    if (clock_gettime(CLOCK_BOOTTIME, &ts)) {
        perror("healthd: clock");
        exit(EXIT_FAILURE);
    }

    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int tick(Health *health) {

    if (stopping()) {
        return -1;
    }
    if (health->active && watchdog_feed(&health->wd)) {
        perror("healthd: watchdog feed");
        return -1;
    }

    return 0;
}

static int descriptor(const char *text) {

    long value = 0;

    if (!*text || strspn(text, "0123456789") != strlen(text)) {
        return -1;
    }
    errno = 0;
    value = strtol(text, NULL, 10);
    if (errno || value < 3 || value > INT_MAX) {
        return -1;
    }
    return (int)value;
}

static int usage(FILE *out) {

    fprintf(out, "usage: healthd A|B [--observe | --once | --active "
            "[--watchdog-fd N]]\n");
    return out == stdout ? EXIT_SUCCESS : EXIT_FAILURE;
}

int main(int argc, char **argv) {

    Health health = {0};
    struct sigaction action = {0};
    const char *device = HEALTH_WATCHDOG;
    int inherited = -1;
    bool once = false;

    if (argc == 2 && !strcmp(argv[1], "--help")) {
        return usage(stdout);
    }
    if (argc < 2 || (strcmp(argv[1], "A") && strcmp(argv[1], "B"))) {
        return usage(stderr);
    }

    health.rescue = argv[1][0] == 'B';
    if (argc > 2) {
        health.active = !strcmp(argv[2], "--active");
        once = !strcmp(argv[2], "--once");
        if (!health.active && !once && strcmp(argv[2], "--observe")) {
            return usage(stderr);
        }
    }
    if (argc > 3) {
        if (argc != 5 || !health.active || strcmp(argv[3], "--watchdog-fd")) {
            return usage(stderr);
        }
        inherited = descriptor(argv[4]);
        if (inherited < 0) {
            return usage(stderr);
        }
        device = NULL;
    }

    action.sa_handler = shutdown_requested;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) || sigaction(SIGINT, &action, NULL)) {
        perror("healthd: signal handler");
        return EXIT_FAILURE;
    }

    if (health.active &&
        watchdog_start(&health.wd, device, inherited, HEALTH_WATCHDOG_SEC)) {
        perror("healthd: cannot take over watchdog");
        return EXIT_FAILURE;
    }
    if (probe_init(&health)) {
        fprintf(stderr, "healthd: check starter/tcp or STARTERD_HTTP_PORT\n");
        return EXIT_FAILURE;
    }

    return monitor(&health, once) ? EXIT_FAILURE : EXIT_SUCCESS;
}
