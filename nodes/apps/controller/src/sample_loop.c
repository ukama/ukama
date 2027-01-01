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
#include "drv_victron.h"
#include "usys_log.h"

#define RETRY_MIN_MS 250
#define RETRY_MAX_MS 5000
#define MAX_READ_FAILURES 3

typedef struct {
    char serial[CONTROLLER_SERIAL_SIZE];
    char product[CONTROLLER_PID_SIZE];
} ChargerIdentity;

typedef struct SerialRequest {
    const MetricsSnapshot *expected;
    FirmwareSettings *settings;
    bool suspend;
    bool done;
    int result;
} SerialRequest;

/* Caller holds loop->lock. Requests only live for the synchronous call. */
static void complete_request(SampleLoop *loop, int result) {

    if (loop->request) {
        loop->request->result = result;
        loop->request->done = true;
        loop->request = NULL;
        pthread_cond_broadcast(&loop->changed);
    }
}

/* A disconnect that races a request must not replay it on the next open. */
static bool stopping(SampleLoop *loop, int delayMs) {

    struct pollfd event = {.fd = loop->stopFd, .events = POLLIN};
    int ready = 0;
    bool stop = false;
    eventfd_t wake = 0;

    do {
        ready = poll(&event, 1, delayMs);
    } while (ready < 0 && errno == EINTR);

    if (ready <= 0) {
        return ready < 0;
    }
    pthread_mutex_lock(&loop->lock);
    eventfd_read(loop->stopFd, &wake);
    stop = loop->closing;
    complete_request(loop, -1);
    pthread_mutex_unlock(&loop->lock);
    return stop;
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

static bool matches_snapshot(SampleLoop *loop, const MetricsSnapshot *expected) {

    MetricsSnapshot now = {0};

    metrics_store_get(loop->store, &now);
    return firmware_identity_fresh(&now) &&
           now.connectionId == expected->connectionId &&
           !strcmp(now.data.serial, expected->data.serial) &&
           !strcmp(now.data.product_id, expected->data.product_id) &&
           !strcmp(now.data.firmware, expected->data.firmware);
}

/* Only this thread touches the serial driver. Keep the port locked through
 * HEX and wait for fresh TEXT before reporting a successful probe. */
static bool handle_request(SampleLoop *loop, AlarmChecker *alarms) {

    VictronCtx *ctx = loop->driverCtx;
    SerialRequest *request = NULL;
    ControllerData data = {0};
    const ControllerData *expected = NULL;
    eventfd_t wake = 0;
    bool reopen = false;
    int result = -1;

    pthread_mutex_lock(&loop->lock);
    if (loop->closing) {
        pthread_mutex_unlock(&loop->lock);
        return true;
    }

    eventfd_read(loop->stopFd, &wake);
    request = loop->request;
    if (!request || !matches_snapshot(loop, request->expected) ||
        !firmware_serial_connected(ctx->fd, loop->config->serialPort)) {
        complete_request(loop, -1);
        pthread_mutex_unlock(&loop->lock);
        return false;
    }

    if (request->suspend) {
        loop->suspended = true;
        metrics_store_maintenance(loop->store);
        pthread_mutex_unlock(&loop->lock);
        return true;
    }
    pthread_mutex_unlock(&loop->lock);

    expected = &request->expected->data;
    result = firmware_serial_query(ctx->fd, loop->config->serialPort,
                                   loop->stopFd, expected->firmware,
                                   request->settings);

    /* Never use a block buffered before Ping or the settings GETs. */
    ctx->stream.used = 0;
    ctx->cached_data.comm_ok = false;
    if (loop->driver->read_data(ctx, &data, loop->stopFd, 0) != VE_FRAME_OK ||
        !live_sample(&data) || !data.serial[0] || !data.product_id[0]) {
        record_failure(loop, alarms, LINK_OFFLINE, "No fresh TEXT after HEX");
        reopen = true;
    } else if (strcmp(expected->serial, data.serial) ||
               strcmp(expected->product_id, data.product_id)) {
        record_failure(loop, alarms, LINK_IDENTITY_MISMATCH,
                       "Charger identity changed during HEX");
        reopen = true;
    } else {
        metrics_store_update(loop->store, &data);
        alarms_check(alarms, &data);
        if (strcmp(expected->firmware, data.firmware)) {
            result = -1;
        }
    }

    pthread_mutex_lock(&loop->lock);
    complete_request(loop, reopen ? -1 : result);
    pthread_mutex_unlock(&loop->lock);
    return reopen;
}

static bool wait_for_resume(SampleLoop *loop) {

    bool suspended = false;

    pthread_mutex_lock(&loop->lock);
    suspended = loop->suspended;
    if (suspended) {
        /* Only acknowledge handoff after the driver has closed the fd. */
        complete_request(loop, 0);
        while (loop->suspended && !loop->closing) {
            pthread_cond_wait(&loop->changed, &loop->lock);
        }
    }
    pthread_mutex_unlock(&loop->lock);
    return suspended;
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
            if (handle_request(loop, alarms)) {
                return;
            }
            delayMs = 0;
            continue;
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
    snprintf(expected.serial, sizeof(expected.serial), "%s", loop->pinnedSerial);
    snprintf(expected.product, sizeof(expected.product), "%s", loop->pinnedPid);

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
            if (wait_for_resume(loop)) {
                delayMs = 0;
                retryMs = RETRY_MIN_MS;
                continue;
            }
        }

        delayMs = retryMs;
        retryMs *= 2;
        if (retryMs > RETRY_MAX_MS) {
            retryMs = RETRY_MAX_MS;
        }
    }

    return NULL;
}

static int request_serial(SampleLoop *loop, const MetricsSnapshot *expected,
                          bool suspend, FirmwareSettings *settings) {

    SerialRequest request = {
        .expected = expected, .settings = settings, .suspend = suspend,
        .result = -1
    };

    if (!loop || !loop->driverCtx || loop->driver != &victron_driver ||
        !expected || !firmware_identity_fresh(expected)) {
        return -1;
    }

    pthread_mutex_lock(&loop->lock);
    if (!loop->closing && !loop->suspended && !loop->request &&
        matches_snapshot(loop, expected)) {
        loop->request = &request;
        if (eventfd_write(loop->stopFd, 1) != 0) {
            loop->request = NULL;
        } else {
            while (!request.done) {
                pthread_cond_wait(&loop->changed, &loop->lock);
            }
        }
    }
    pthread_mutex_unlock(&loop->lock);
    return request.result;
}

int sample_loop_ping(SampleLoop *loop, const MetricsSnapshot *expected) {

    return request_serial(loop, expected, false, NULL);
}

int sample_loop_settings(SampleLoop *loop, const MetricsSnapshot *expected,
                         FirmwareSettings *settings) {

    FirmwareSettings observed = {0};

    if (!settings || request_serial(loop, expected, false, &observed) != 0) {
        return -1;
    }
    *settings = observed;
    return 0;
}

int sample_loop_suspend(SampleLoop *loop, const MetricsSnapshot *expected) {

    return request_serial(loop, expected, true, NULL);
}

void sample_loop_resume(SampleLoop *loop) {

    if (!loop || !loop->driverCtx) {
        return;
    }

    pthread_mutex_lock(&loop->lock);
    if (loop->suspended && !loop->request) {
        loop->suspended = false;
        pthread_cond_broadcast(&loop->changed);
    }
    pthread_mutex_unlock(&loop->lock);
}

int sample_loop_start(SampleLoop *loop, const Config *config,
                      const ControllerDriver *driver, MetricsStore *store) {

    return sample_loop_start_pinned(loop, config, driver, store, NULL, NULL);
}

int sample_loop_start_pinned(SampleLoop *loop, const Config *config,
                             const ControllerDriver *driver, MetricsStore *store,
                             const char *pid, const char *serial) {

    if (!loop || !config || !driver || !store || !config->serialPort) {
        return -1;
    }

    if (serial && config->expectedSerial && strcmp(serial, config->expectedSerial)) {
        return -1;
    }
    if (!serial) {
        serial = config->expectedSerial;
    }
    if ((serial && strlen(serial) >= sizeof(loop->pinnedSerial)) ||
        (pid && strlen(pid) >= sizeof(loop->pinnedPid))) {
        return -1;
    }

    memset(loop, 0, sizeof(*loop));
    snprintf(loop->pinnedPid, sizeof(loop->pinnedPid), "%s", pid ? pid : "");
    snprintf(loop->pinnedSerial, sizeof(loop->pinnedSerial), "%s",
             serial ? serial : "");
    loop->config = config;
    loop->driver = driver;
    loop->store = store;
    loop->stopFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (loop->stopFd < 0) {
        return -1;
    }

    if (pthread_mutex_init(&loop->lock, NULL) != 0) {
        close(loop->stopFd);
        return -1;
    }
    if (pthread_cond_init(&loop->changed, NULL) != 0) {
        pthread_mutex_destroy(&loop->lock);
        close(loop->stopFd);
        return -1;
    }

    loop->driverCtx = calloc(1, driver->ctx_size);
    if (!loop->driverCtx ||
        pthread_create(&loop->thread, NULL, sample_thread, loop) != 0) {
        free(loop->driverCtx);
        loop->driverCtx = NULL;
        pthread_cond_destroy(&loop->changed);
        pthread_mutex_destroy(&loop->lock);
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

    pthread_mutex_lock(&loop->lock);
    loop->closing = true;
    pthread_cond_broadcast(&loop->changed);
    while (eventfd_write(loop->stopFd, 1) < 0 && errno == EINTR) {
        continue;
    }
    pthread_mutex_unlock(&loop->lock);

    pthread_join(loop->thread, NULL);
    pthread_cond_destroy(&loop->changed);
    pthread_mutex_destroy(&loop->lock);
    close(loop->stopFd);
    loop->stopFd = -1;
    free(loop->driverCtx);
    loop->driverCtx = NULL;
}
