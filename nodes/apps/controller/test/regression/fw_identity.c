/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Synthetic VE.Direct frames and fixed HEX request/reply transcripts. */
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>

#include "peer.h"
#include "sample_loop.h"
#include "time_util.h"

#define ID     "\r\nPID\t0xA073\r\nSER#\tTEST-42"
#define LIVE   ID "\r\nFW\t159\r\nV\t51000\r\nPPV\t0"

typedef struct {
    const char *request;
    const char *reply;
} Exchange;

typedef struct {
    int master;
    const Exchange *steps;
    int count;
    const char *text;
} Peer;

static const Exchange settings[] = {
    {":7EAED0077\n", ":7EAED003047\n"},
    {":7EFED0072\n", ":7EFED003042\n"},
    {":7F1ED0070\n", ":7F1ED00FF71\n"},
    {":7F7ED006A\n", ":7F7ED009015C5\n"},
    {":7F6ED006B\n", ":7F6ED0018153E\n"},
    {":7F0ED0071\n", ":7F0ED009600DB\n"},
    {":7FDED0064\n", ":7FDED000064\n"},
    {":70002004C\n", ":70002000448\n"},
    {":70E200020\n", ":70E20000020\n"}
};

int alarms_send_notification(const Config *config, AlarmType type,
                             Severity severity, const char *message) {

    (void)config;
    (void)type;
    (void)severity;
    (void)message;
    return 0;
}

static MetricsSnapshot wait_for(MetricsStore *store, LinkState state,
                                uint64_t minimum) {

    MetricsSnapshot snap = {0};
    uint64_t deadline = time_monotonic_ms() + 3000;

    do {
        metrics_store_get(store, &snap);
        if (snap.linkState == state && snap.total_samples >= minimum) {
            return snap;
        }
        usleep(5000);
    } while (time_monotonic_ms() < deadline);

    require(false, "Expected link state and sample count");
    return snap;
}

static void *reply_thread(void *arg) {

    Peer *peer = arg;
    struct pollfd serial = {.fd = peer->master, .events = POLLIN};
    const Exchange *step = NULL;
    size_t j = 0;
    int i = 0;
    char byte = 0;

    for (i = 0; i < peer->count; i++) {
        step = &peer->steps[i];
        for (j = 0; step->request[j]; j++) {
            require(poll(&serial, 1, 2000) == 1 &&
                    read(peer->master, &byte, 1) == 1 &&
                    byte == step->request[j], "Expected only approved Ping or GET");
        }
        send_bytes(peer->master, step->reply, strlen(step->reply));
    }

    send_frame(peer->master, peer->text);
    return NULL;
}

static int exchange(SampleLoop *loop, Peer *peer, FirmwareSettings *result) {

    pthread_t responder = 0;
    MetricsSnapshot snap = {0};
    int status = 0;

    metrics_store_get(loop->store, &snap);
    require(pthread_create(&responder, NULL, reply_thread, peer) == 0, "Start peer");
    if (result) {
        status = sample_loop_settings(loop, &snap, result);
    } else {
        status = sample_loop_ping(loop, &snap);
    }
    pthread_join(responder, NULL);
    return status;
}

static void check_hex(SampleLoop *loop, int master) {

    Exchange probe = {":154\n", ":A0102000543\n:55941B6\n"};
    Exchange error = {":7EAED0077\n", ":7EAED013046\n"};
    Peer peer = {.master = master, .steps = &probe, .count = 1, .text = LIVE};
    FirmwareSettings values = {0};

    check(exchange(loop, &peer, NULL) == 0,
          "Ping matches application version, skips async and verifies fresh TEXT");
    probe.reply = ":55941B5\n";
    check(exchange(loop, &peer, NULL) != 0, "Bad Ping checksum rejected");
    probe.reply = ":55841B7\n";
    check(exchange(loop, &peer, NULL) != 0, "Wrong Ping version rejected");
    probe.reply = ":55901F6\n";
    check(exchange(loop, &peer, NULL) != 0, "Bootloader Ping rejected");

    peer.steps = &error;
    check(exchange(loop, &peer, &values) != 0, "GET error flags rejected");
    error.reply = ":7EFED003042\n";
    check(exchange(loop, &peer, &values) != 0, "Wrong GET register rejected");
    peer.steps = settings;
    peer.count = sizeof(settings) / sizeof(settings[0]);
    check(exchange(loop, &peer, &values) == 0 &&
          values.nominalV == 48 && values.batteryType == 255 &&
          values.absorptionCv == 5520 && values.floatCv == 5400 &&
          values.maxCurrentDa == 150 && values.equalizationDays == 0 &&
          values.deviceMode == 4 && values.networkMode == 0,
          "Nine GETs decode exact register widths, endianness and settings");
}

int main(int argc, char **argv) {

    SampleLoop loop = {0};
    MetricsStore store = {0};
    MetricsSnapshot snap = {0};
    MetricsSnapshot before = {0};
    Config config = {.sampleMs = 10, .baudRate = 19200};
    struct pollfd port = {.events = POLLIN};
    int owner = -1;

    require(argc == 2, "Pass a private serial link path");
    config.serialPort = argv[1];
    port.fd = plug_peer(config.serialPort);
    require(metrics_store_init(&store) == 0, "Store init");
    require(sample_loop_start_pinned(&loop, &config, &victron_driver,
            &store, "0xA073", "TEST-42") == 0, "Start pinned worker");
    wait_for(&store, LINK_VERIFYING, 0);

    send_frame(port.fd, ID "\r\nV\t51000");
    snap = wait_for(&store, LINK_ONLINE, 1);
    check(!firmware_identity_fresh(&snap) && sample_loop_suspend(&loop, &snap) != 0,
          "Live charger without firmware cannot begin maintenance");
    send_frame(port.fd, LIVE);
    snap = wait_for(&store, LINK_ONLINE, snap.total_samples + 1);
    check(firmware_identity_fresh(&snap) && snap.data.firmwareStamp.observedMs &&
          snap.data.serialStamp.observedMs && snap.data.pidStamp.observedMs,
          "Current connection reports all three identity observation times");

    send_frame(port.fd, "\r\nH19\t123");
    before = wait_for(&store, LINK_ONLINE, snap.total_samples + 1);
    check(before.data.firmwareStamp.frame == snap.data.firmwareStamp.frame,
          "Sparse block preserves the firmware observation time");
    before.data.serialStamp.monotonicMs -= CONTROLLER_MAX_AGE_MS;
    check(!firmware_identity_fresh(&before) && sample_loop_ping(&loop, &before) != 0,
          "Expired serial makes inventory ineligible");
    check(poll(&port, 1, 50) == 0, "Passive inventory and failed checks write no bytes");
    check_hex(&loop, port.fd);

    metrics_store_get(&store, &before);
    check(sample_loop_suspend(&loop, &before) == 0, "Serial worker acknowledged release");
    metrics_store_get(&store, &snap);
    check(!snap.data.comm_ok && !firmware_identity_fresh(&snap) &&
          snap.linkState == LINK_MAINTENANCE && !snap.device[0],
          "Updater handoff invalidates identity and hides all live measurements");
    owner = open(config.serialPort, O_RDONLY | O_NOCTTY | O_NONBLOCK);
    check(owner >= 0 && flock(owner, LOCK_EX | LOCK_NB) == 0,
          "Updater can take the exclusive lock before telemetry resumes");
    close(owner);
    usleep(300000);
    metrics_store_get(&store, &snap);
    check(snap.linkState == LINK_MAINTENANCE && !snap.data.comm_ok,
          "No retry during updater ownership");
    sample_loop_resume(&loop);
    wait_for(&store, LINK_VERIFYING, 0);
    send_frame(port.fd, LIVE);
    snap = wait_for(&store, LINK_ONLINE, before.total_samples + 1);
    check(snap.connectionId != before.connectionId &&
          sample_loop_suspend(&loop, &before) != 0,
          "A prior connection cannot authorize this handoff");

    send_frame(port.fd, ID "\r\nFW\t---\r\nV\t50000");
    snap = wait_for(&store, LINK_ONLINE, snap.total_samples + 1);
    check(!firmware_identity_fresh(&snap), "Unavailable version invalidates inventory");
    sample_loop_stop(&loop);
    close(port.fd);
    unlink(config.serialPort);
    metrics_store_free(&store);
    return 0;
}
