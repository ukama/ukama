/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SAMPLE_LOOP_H
#define SAMPLE_LOOP_H

#include <pthread.h>
#include <stdbool.h>

#include "config.h"
#include "driver.h"
#include "metrics_store.h"

/* The sampling thread owns the serial device for its entire lifetime. */
typedef struct {
    pthread_t               thread;
    int                     stopFd;
    const Config            *config;
    const ControllerDriver  *driver;
    void                    *driverCtx;
    MetricsStore            *store;
} SampleLoop;

int sample_loop_start(SampleLoop *loop, const Config *config,
                      const ControllerDriver *driver, MetricsStore *store);
void sample_loop_stop(SampleLoop *loop);

#endif /* SAMPLE_LOOP_H */
