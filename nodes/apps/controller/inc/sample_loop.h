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
#include "firmware_serial.h"

struct SerialRequest;

/* The sampling thread owns the serial device for its entire lifetime. */
typedef struct {
    pthread_t               thread;
    int                     stopFd;
    const Config            *config;
    const ControllerDriver  *driver;
    void                    *driverCtx;
    MetricsStore            *store;

    /* A single synchronous maintenance request, never a queue of writes. */
    pthread_mutex_t         lock;
    pthread_cond_t          changed;
    struct SerialRequest    *request;
    bool                    closing;
    bool                    suspended;
    char                    pinnedPid[CONTROLLER_PID_SIZE];
    char                    pinnedSerial[CONTROLLER_SERIAL_SIZE];
} SampleLoop;

int sample_loop_start(SampleLoop *loop, const Config *config,
                      const ControllerDriver *driver, MetricsStore *store);
int sample_loop_start_pinned(SampleLoop *loop, const Config *config,
                             const ControllerDriver *driver, MetricsStore *store,
                             const char *pid, const char *serial);
void sample_loop_stop(SampleLoop *loop);

int sample_loop_ping(SampleLoop *loop, const MetricsSnapshot *expected);
int sample_loop_settings(SampleLoop *loop, const MetricsSnapshot *expected,
                         FirmwareSettings *settings);
int sample_loop_suspend(SampleLoop *loop, const MetricsSnapshot *expected);
void sample_loop_resume(SampleLoop *loop);

#endif /* SAMPLE_LOOP_H */
