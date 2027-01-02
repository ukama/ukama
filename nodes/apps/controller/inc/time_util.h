/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef TIME_UTIL_H
#define TIME_UTIL_H

#include <stdint.h>
#include <sys/time.h>
#include <time.h>

static inline uint64_t time_now_ms(void) {

    struct timeval tv = {0};

    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static inline uint64_t time_monotonic_ms(void) {

    struct timespec ts = {0};

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

#endif /* TIME_UTIL_H */
