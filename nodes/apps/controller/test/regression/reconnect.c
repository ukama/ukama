/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <sys/eventfd.h>

#include "peer.h"
#include "sample_loop.h"
#include "alarms.h"
#include "time_util.h"

#define IDENTITY "\r\nPID\t0xA073\r\nSER#\tTEST-42"

static int raised = 0;
static int cleared = 0;

/* Only the sampling thread writes these. Inspect them after joining. */
int alarms_send_notification(const Config *config, AlarmType type,
                             Severity severity, const char *message) {

    (void)config;
    (void)message;

    if (type == ALARM_COMMUNICATION_LOST) {
        if (severity == SEVERITY_OK) {
            cleared++;
        } else {
            raised++;
        }
    }

    return 0;
}

static MetricsSnapshot wait_for(MetricsStore *store, LinkState state,
                                uint64_t previous) {

    MetricsSnapshot snap = {0};
    uint64_t deadline = time_monotonic_ms() + 6000;

    do {
        metrics_store_get(store, &snap);
        if (snap.linkState == state && snap.total_samples >= previous) {
            return snap;
        }
        usleep(5000);
    } while (time_monotonic_ms() < deadline);

    fprintf(stderr, "Expected state %d, got %d (%s)\n", state,
            snap.linkState, snap.lastError);
    exit(1);
}

static void buffered_hangup(void) {

    VictronCtx ctx = {0};
    ControllerData data = {0};
    char bytes[256] = {0};
    size_t length = 0;
    int master = open_peer(&ctx);
    int stopFd = eventfd(0, EFD_CLOEXEC);
    int result = 0;

    require(stopFd >= 0, "Create stop event");
    length = make_frame(bytes, sizeof(bytes), IDENTITY "\r\nPPV\t100");
    length += make_frame(bytes + length, sizeof(bytes) - length,
                         IDENTITY "\r\nPPV\t219");
    send_bytes(master, bytes, length);
    result = victron_driver.read_data(&ctx, &data, stopFd, 0);
    require(result == VE_FRAME_OK && data.pv_power_w == 100, "First block");

    close(master);
    result = victron_driver.read_data(&ctx, &data, stopFd, 350);
    check(result == VE_DISCONNECTED, "Hangup takes priority over a buffered block");
    victron_close(&ctx);
    close(stopFd);
}

int main(int argc, char **argv) {

    Config config = {.sampleMs = 10, .baudRate = 19200};
    MetricsStore store = {0};
    MetricsSnapshot snap = {0};
    SampleLoop loop = {0};
    uint64_t goodMs = 0;
    uint64_t startedMs = 0;
    int master = -1;

    require(argc == 2, "Pass a private serial link path");
    config.serialPort = argv[1];
    require(metrics_store_init(&store) == 0, "Initialize store");
    require(sample_loop_start(&loop, &config, &victron_driver, &store) == 0,
            "Start serial worker");

    snap = wait_for(&store, LINK_OFFLINE, 3);
    check(!snap.data.comm_ok && !snap.lastGoodMonoMs,
          "Missing device leaves the worker available without readings");

    master = plug_peer(config.serialPort);
    snap = wait_for(&store, LINK_VERIFYING, 0);
    check(!snap.data.comm_ok, "Opening a port alone does not restore service");

    send_frame(master, "\r\nV\t54000");
    snap = wait_for(&store, LINK_VERIFYING, snap.total_samples + 1);
    check(!snap.data.comm_ok && !snap.data.timestamp_ms,
          "An unidentified voltage is withheld");

    send_frame(master, "\r\nPID\tinvalid\r\nSER#\tTEST-42\r\nI\t8900");
    snap = wait_for(&store, LINK_VERIFYING, snap.total_samples + 1);
    check(!snap.data.comm_ok, "Malformed PID cannot establish identity");

    send_frame(master, IDENTITY "\r\nPPV\t0");
    snap = wait_for(&store, LINK_ONLINE, 0);
    check(snap.data.comm_ok && !snap.data.fields[FIELD_VOLTAGE].valid &&
          !snap.data.fields[FIELD_CURRENT].valid &&
          snap.data.fields[FIELD_PV_POWER].valid && snap.data.pv_power_w == 0,
          "First verified sample keeps real zero and discards unverified data");
    goodMs = snap.data.timestamp_ms;

    send_bytes(master, "\r\nV\t555", 7);
    unlink(config.serialPort);
    close(master);
    snap = wait_for(&store, LINK_OFFLINE, 0);
    check(!snap.data.comm_ok && snap.data.timestamp_ms == goodMs,
          "Unplug hides readings and preserves the last measurement time");

    master = plug_peer(config.serialPort);
    wait_for(&store, LINK_VERIFYING, 0);
    send_frame(master, "\r\nPID\t0xA073\r\nSER#\tOTHER\r\nV\t60000");
    snap = wait_for(&store, LINK_IDENTITY_MISMATCH, 0);
    check(!snap.data.comm_ok && snap.data.timestamp_ms == goodMs &&
          strcmp(snap.data.serial, "TEST-42") == 0,
          "A different serial on the same path cannot replace the charger");

    unlink(config.serialPort);
    close(master);
    master = plug_peer(config.serialPort);
    snap = wait_for(&store, LINK_VERIFYING, 0);
    send_frame(master, IDENTITY "\r\nH19\t123");
    snap = wait_for(&store, LINK_VERIFYING, snap.total_samples + 1);
    check(!snap.data.comm_ok, "History alone cannot bring a replugged charger online");

    send_frame(master, IDENTITY "\r\nV\t51000\r\nI\t1200");
    snap = wait_for(&store, LINK_ONLINE, 0);
    check(snap.reconnects == 1 && snap.data.batt_voltage_v == 51.0 &&
          !snap.data.fields[FIELD_PV_POWER].valid &&
          snap.data.batt_current_a == 1.2,
          "The original charger recovers with fresh fields only");

    goodMs = snap.data.timestamp_ms;
    snap = wait_for(&store, LINK_STALE, 0);
    send_frame(master, "\r\nV\t54000");
    snap = wait_for(&store, LINK_VERIFYING, snap.total_samples + 1);
    check(!snap.data.comm_ok && snap.data.timestamp_ms == goodMs,
          "Timeout requires renewed identity even on an open UART");

    send_frame(master, IDENTITY "\r\nPPV\t133");
    snap = wait_for(&store, LINK_ONLINE, 0);
    check(snap.data.pv_power_w == 133 && !snap.data.fields[FIELD_VOLTAGE].valid,
          "Timeout recovery excludes unverified voltage");

    startedMs = time_monotonic_ms();
    sample_loop_stop(&loop);
    check(time_monotonic_ms() - startedMs < 500,
          "Shutdown wakes the serial worker");
    check(raised == 2 && cleared == 2,
          "Exactly one raise and clear per debounced outage");

    close(master);
    unlink(config.serialPort);
    metrics_store_free(&store);
    buffered_hangup();
    return 0;
}
