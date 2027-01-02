/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Exercise the receive worker with actual kernel pipes and an eventfd. */
#include <linux/can/error.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "can_transport.h"
#include "drv_pylontech.h"

#if BATTERY_TEST != 1
#error "The transport test needs BATTERY_TEST=1"
#endif

static atomic_int state = CAN_STOPPED;
static atomic_int lastError = 0;
static atomic_int frameCount = 0;
static atomic_int ticks = 0;
static struct can_frame received[8] = {0};

void metrics_store_link(MetricsStore *store, CanState next, int errorNumber) {

    (void)store;
    atomic_store(&lastError, errorNumber);
    atomic_store(&state, next);
}

void metrics_store_frame(MetricsStore *store, const struct can_frame *frame) {

    int index = atomic_load(&frameCount);

    (void)store;
    if (index < (int)(sizeof(received) / sizeof(received[0]))) {
        received[index] = *frame;
    }
    atomic_fetch_add(&frameCount, 1);
}

void metrics_store_frame_at(MetricsStore *store, const struct can_frame *frame,
                            uint64_t receivedMs) {

    (void)store;
    (void)frame;
    (void)receivedMs;
    fprintf(stderr, "FAIL  Test pipe used a SocketCAN timestamp\n");
    exit(EXIT_FAILURE);
}

void metrics_store_tick(MetricsStore *store) {

    (void)store;
    atomic_fetch_add(&ticks, 1);
}

static void check(bool passed, const char *message) {

    if (!passed) {
        fprintf(stderr, "FAIL  %s\n", message);
        exit(EXIT_FAILURE);
    }
    printf("PASS  %s\n", message);
}

static bool wait_for(atomic_int *counter, int expected) {

    int i = 0;

    for (i = 0; i < 300; i++) {
        if ((counter == &ticks && atomic_load(counter) >= expected) ||
            atomic_load(counter) == expected) {
            return true;
        }
        usleep(10000);
    }
    return false;
}

static uint64_t now_ms(void) {

    struct timespec now = {0};

    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void test_no_bus(MetricsStore *store) {

    CanTransport transport = {0};
    uint64_t start = 0;

    check(can_transport_start(&transport, NULL, store) != 0 &&
          can_transport_start(&transport, "", store) != 0 &&
          can_transport_start(&transport, "way-too-long-for-ifname",
                              store) != 0,
          "Reject missing or truncated CAN interface names");

    atomic_store(&state, CAN_STOPPED);
    check(can_transport_start(&transport, "lo", store) == 0 &&
          wait_for(&state, CAN_OFFLINE) && atomic_load(&lastError) > 0,
          "Worker stays alive without a usable CAN interface");
    check(wait_for(&ticks, 1), "Expiry checks run while waiting to reconnect");

    start = now_ms();
    can_transport_stop(&transport);
    can_transport_stop(&transport);
    check(atomic_load(&state) == CAN_STOPPED && now_ms() - start < 1000,
          "Stop during retry wakes the worker and is idempotent");
}

static void test_pipe(MetricsStore *store) {

    CanTransport transport = {0};
    struct can_frame sample = {.can_id = PYLON_ID_SOC, .can_dlc = 4,
                               .data = {53, 0, 99, 0}};
    struct can_frame error = {.can_id = CAN_ERR_FLAG | CAN_ERR_ACK,
                              .can_dlc = CAN_ERR_DLC};
    struct can_frame off = {.can_id = CAN_ERR_FLAG | CAN_ERR_BUSOFF,
                            .can_dlc = CAN_ERR_DLC};
    struct can_frame pair[] = {error, off};
    const uint8_t *bytes = (const uint8_t *)&sample;
    size_t rest = sizeof(sample) - 3;
    int ends[2] = {-1, -1};
    int before = 0;

    if (pipe(ends) || dup2(ends[0], STDIN_FILENO) < 0) {
        perror("transport test pipe");
        exit(EXIT_FAILURE);
    }
    if (ends[0] != STDIN_FILENO) {
        close(ends[0]);
    }

    check(can_transport_start(&transport, "stdin", store) == 0 &&
          wait_for(&state, CAN_ONLINE), "Attach to the isolated CAN test pipe");

    before = atomic_load(&ticks);
    check(write(ends[1], bytes, 3) == 3 && wait_for(&ticks, before + 1) &&
          !atomic_load(&frameCount),
          "A partial record cannot publish a sample");

    check(write(ends[1], bytes + 3, rest) == (ssize_t)rest &&
          wait_for(&frameCount, 1) &&
          !memcmp(received, &sample, sizeof(sample)),
          "Read a split CAN record intact");

    check(write(ends[1], pair, sizeof(pair)) == (ssize_t)sizeof(pair) &&
          wait_for(&state, CAN_BUS_OFF) && atomic_load(&frameCount) == 3 &&
          !memcmp(&received[1], pair, sizeof(pair)),
          "Forward CAN errors and flag bus-off in wire order");

    usleep(400000);
    check(atomic_load(&state) == CAN_BUS_OFF,
          "Reopening the transport alone cannot clear bus-off");
    check(write(ends[1], &sample, sizeof(sample)) == (ssize_t)sizeof(sample) &&
          wait_for(&frameCount, 4) && atomic_load(&state) == CAN_ONLINE,
          "Fresh data restores the link after bus-off");

    close(ends[1]);
    check(wait_for(&state, CAN_OFFLINE) && atomic_load(&lastError) != 0,
          "Input loss invalidates the active link");
    can_transport_stop(&transport);
}

int main(void) {

    MetricsStore store = {0};

    test_no_bus(&store);
    test_pipe(&store);
    return 0;
}
