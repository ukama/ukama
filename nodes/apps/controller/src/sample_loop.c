/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include "sample_loop.h"
#include "alarms.h"
#include "time_util.h"
#include "vedirect_text.h"
#include "usys_log.h"

#define RETRY_MIN_MS 250
#define RETRY_MAX_MS 5000
#define MAX_READ_FAILURES 3

typedef struct {
    char serial[CONTROLLER_SERIAL_SIZE];
    char product[CONTROLLER_PID_SIZE];
} ChargerIdentity;

/* A pending stop also interrupts the serial poll in the driver. */
static bool stopping(const SampleLoop *loop, int delayMs) {

    struct pollfd event = {.fd = loop->stopFd, .events = POLLIN};
    int ready = 0;

    do {
        ready = poll(&event, 1, delayMs);
    } while (ready < 0 && errno == EINTR);

    return ready != 0;
}

static bool live_sample(const ControllerData *data) {

    int i = 0;

    for (i = 0; i < FIELD_COUNT; i++) {
        if (i == FIELD_YIELD_TOTAL || i == FIELD_YIELD_TODAY) {
            continue;
        }

        if (data->fields[i].valid && data->fields[i].frame == data->frame) {
            return true;
        }
    }

    return false;
}

static LinkState check_identity(ChargerIdentity *expected,
                                const ControllerData *data, bool online) {

    const char *pid = data->product_id;
    const char *serial = data->serial;

    if ((expected->serial[0] && serial[0] && strcmp(expected->serial, serial)) ||
        (expected->product[0] && pid[0] && strcasecmp(expected->product, pid))) {
        return LINK_IDENTITY_MISMATCH;
    }

    if (!serial[0] || !pid[0] || (!online && !live_sample(data))) {
        return LINK_VERIFYING;
    }

    if (!expected->product[0]) {
        snprintf(expected->serial, sizeof(expected->serial), "%s", serial);
        snprintf(expected->product, sizeof(expected->product), "%s", pid);
    }

    return LINK_ONLINE;
}

static void record_failure(SampleLoop *loop, AlarmChecker *alarms,
                           LinkState state, const char *message) {

    metrics_store_set_error(loop->store, state, message);
    alarms_check_comm_failure(alarms, false);
}

/* Keep one bad frame or timeout from discarding the following good block. */
static void read_samples(SampleLoop *loop, AlarmChecker *alarms,
                         ChargerIdentity *expected, int *retryMs) {

    ControllerData data = {0};
    LinkState state = LINK_VERIFYING;
    bool online = false;
    uint64_t startedMs = 0;
    uint64_t nextMs = 0;
    uint64_t nowMs = 0;
    int failures = 0;
    int result = 0;
    int delayMs = 0;

    alarms_reset_samples(alarms);

    for (;;) {
        startedMs = time_monotonic_ms() + (uint64_t)delayMs;
        result = loop->driver->read_data(loop->driverCtx, &data,
                                         loop->stopFd, delayMs);
        if (result == VE_STOPPED) {
            return;
        }
        if (result == VE_DISCONNECTED) {
            record_failure(loop, alarms, LINK_OFFLINE, "Serial device disconnected");
            return;
        }

        if (result != VE_FRAME_OK) {
            online = false;
            alarms_reset_samples(alarms);
            failures++;
            if (failures >= MAX_READ_FAILURES) {
                record_failure(loop, alarms, LINK_OFFLINE, "Repeated read failures");
                return;
            }
            record_failure(loop, alarms, LINK_STALE,
                           result == VE_TIMEOUT ? "Read timeout" : "Invalid frame");
            delayMs = 0;
            continue;
        }

        failures = 0;
        state = check_identity(expected, &data, online);
        if (state == LINK_IDENTITY_MISMATCH) {
            record_failure(loop, alarms, state, "Unexpected charger PID or serial");
            return;
        }

        if (state != LINK_ONLINE) {
            online = false;
            record_failure(loop, alarms, LINK_VERIFYING,
                           "Waiting for charger identity and live data");
        } else {
            online = true;
            *retryMs = RETRY_MIN_MS;
            metrics_store_update(loop->store, &data);
            alarms_check(alarms, &data);
        }

        nowMs = time_monotonic_ms();
        nextMs = startedMs + loop->config->sampleMs;
        delayMs = 0;
        if (nextMs > nowMs) {
            delayMs = (int)(nextMs - nowMs);
        }
    }
}

static void *sample_thread(void *arg) {

    SampleLoop *loop = arg;
    const Config *config = loop->config;
    AlarmChecker alarms = {0};
    ChargerIdentity expected = {0};
    char device[PATH_MAX] = {0};
    int retryMs = RETRY_MIN_MS;
    int delayMs = 0;

    alarms_init(&alarms, config, loop->store);
    if (config->expectedSerial) {
        snprintf(expected.serial, sizeof(expected.serial), "%s",
                 config->expectedSerial);
    }

    while (!stopping(loop, delayMs)) {
        /* Resolve the configured name again after every USB re-enumeration. */
        if (!realpath(config->serialPort, device)) {
            record_failure(loop, &alarms, LINK_OFFLINE, "Serial path unavailable");
        } else if (loop->driver->open(loop->driverCtx, device,
                                      config->baudRate) != 0) {
            record_failure(loop, &alarms, LINK_OFFLINE, "Cannot open serial device");
        } else {
            metrics_store_opened(loop->store, device);
            read_samples(loop, &alarms, &expected, &retryMs);
            loop->driver->close(loop->driverCtx);
        }

        delayMs = retryMs;
        retryMs *= 2;
        if (retryMs > RETRY_MAX_MS) {
            retryMs = RETRY_MAX_MS;
        }
    }

    return NULL;
}

int sample_loop_start(SampleLoop *loop, const Config *config,
                      const ControllerDriver *driver, MetricsStore *store) {

    if (!loop || !config || !driver || !store || !config->serialPort) {
        return -1;
    }

    loop->config = config;
    loop->driver = driver;
    loop->store = store;
    loop->stopFd = eventfd(0, EFD_CLOEXEC);
    if (loop->stopFd < 0) {
        return -1;
    }

    loop->driverCtx = calloc(1, driver->ctx_size);
    if (!loop->driverCtx ||
        pthread_create(&loop->thread, NULL, sample_thread, loop) != 0) {
        free(loop->driverCtx);
        loop->driverCtx = NULL;
        close(loop->stopFd);
        loop->stopFd = -1;
        return -1;
    }

    return 0;
}

void sample_loop_stop(SampleLoop *loop) {

    if (!loop || !loop->driverCtx) {
        return;
    }

    while (eventfd_write(loop->stopFd, 1) < 0 && errno == EINTR) {
        continue;
    }
    pthread_join(loop->thread, NULL);
    close(loop->stopFd);
    loop->stopFd = -1;
    free(loop->driverCtx);
    loop->driverCtx = NULL;
}
