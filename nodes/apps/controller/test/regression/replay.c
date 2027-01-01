/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Exercise the original twelve Power Bench cases through the public driver. */
#include "peer.h"

static const char first[] =
    "\r\nPID\t0xA073\r\nFW\t159\r\nV\t51000\r\nI\t2000"
    "\r\nVPV\t61000\r\nPPV\t108\r\nCS\t252\r\nERR\t67";
static const char second[] =
    "\r\nV\t52000\r\nI\t2000\r\nVPV\t61000\r\nPPV\t110"
    "\r\nCS\t3\r\nERR\t0";

static void boundaries(void) {

    VictronCtx ctx = {0};
    ControllerData data = {0};
    char buf[256] = {0};
    size_t a = make_frame(buf, sizeof(buf), first);
    size_t b = make_frame(buf + a, sizeof(buf) - a, second);
    int fd = open_peer(&ctx);

    send_bytes(fd, buf, a + b);
    check(victron_read_data(&ctx, &data) == 0 &&
          data.batt_voltage_v == 51.0 && data.batt_current_a == 2.0 &&
          data.pv_power_w == 108.0 && data.error_code == 67,
          "First block, engineering units and error code");
    check(strcmp(charge_state_str(data.charge_state), "external_control") == 0,
          "CS 252 is reported as external control");
    check(victron_read_data(&ctx, &data) == 0 && data.batt_voltage_v == 52.0,
          "Two blocks in one write, second readable without new input");

    send_bytes(fd, buf, a + 2);
    require(victron_read_data(&ctx, &data) == 0 && data.batt_voltage_v == 51.0,
            "First frame of split pair");
    send_bytes(fd, buf + a + 2, b - 2);
    check(victron_read_data(&ctx, &data) == 0 && data.batt_voltage_v == 52.0,
          "Next block retains leading CRLF across a read boundary");

    victron_close(&ctx);
    close(fd);
}

static void validity(void) {

    VictronCtx ctx = {0};
    ControllerData data = {0};
    char buf[256] = {0};
    size_t length = make_frame(buf, sizeof(buf), second);
    int fd = open_peer(&ctx);

    buf[length - 1] ^= 1;
    send_bytes(fd, buf, length);
    check(victron_read_data(&ctx, &data) == VE_INVALID && !data.comm_ok,
          "Corrupted checksum rejected");

    sample(fd, &ctx, &data, second);
    check(data.batt_voltage_v == 52.0, "Recovery on next valid block");

    sample(fd, &ctx, &data, "\r\nH19\t4567\r\nH20\t123");
    check(data.batt_voltage_v == 52.0 && data.pv_power_w == 110.0 &&
          data.yield_total_kwh == 45.67 && data.yield_today_kwh == 1.23,
          "History-only update preserves voltage and power");

    sample(fd, &ctx, &data, "\r\nV\tbad\r\nPPV\t245xx\r\nCS\tbad\r\nERR\tx");
    check(!data.fields[FIELD_VOLTAGE].valid &&
          !data.fields[FIELD_PV_POWER].valid &&
          !data.fields[FIELD_STATE].valid && !data.fields[FIELD_ERROR].valid,
          "Invalid numbers do not decode to zero or a numeric prefix");

    sample(fd, &ctx, &data, "\r\nV\t51000\r\nPPV\t108\r\nT\t---");
    check(isnan(data.temperature_c) && !data.fields[FIELD_TEMPERATURE].valid,
          "Missing temperature marker does not become zero");

    victron_close(&ctx);
    close(fd);
}

static void freshness(void) {

    VictronCtx ctx = {0};
    ControllerData data = {0};
    MetricsStore store = {0};
    MetricsSnapshot snap = {0};
    int fd = open_peer(&ctx);
    int result = 0;
    clock_t start = 0;
    double cpuMs = 0.0;

    require(metrics_store_init(&store) == 0, "Metrics store");
    sample(fd, &ctx, &data, second);
    metrics_store_update(&store, &data);

    usleep(50000);
    metrics_store_set_error(&store, LINK_STALE, "simulated failure");
    metrics_store_get(&store, &snap);
    check(!snap.data.comm_ok, "Store reports communication failure");
    check(snap.data.timestamp_ms == data.timestamp_ms &&
          snap.lastAttemptMs > snap.data.timestamp_ms,
          "Failed read leaves last sample timestamp unchanged");

    metrics_store_free(&store);
    close(fd);

    start = clock();
    result = victron_read_data(&ctx, &data);
    cpuMs = (clock() - start) * 1000.0 / CLOCKS_PER_SEC;
    check(result == VE_DISCONNECTED && cpuMs < 100.0,
          "Disconnected PTY returns failure without busy polling");
    victron_close(&ctx);
}

int main(void) {

    boundaries();
    validity();
    freshness();

    return 0;
}
