/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "peer.h"
#include "alarms.h"

static int events[SEVERITY_CRITICAL + 1] = {0};

/* Do not contact notify.d from a driver regression. */
int alarms_send_notification(const Config *cfg, AlarmType type,
                             Severity severity, const char *message) {

    (void)cfg;
    (void)type;
    (void)message;

    events[severity]++;

    return 0;
}

static void measurements(int fd, VictronCtx *ctx, MetricsStore *store) {

    ControllerData data = {0};
    MetricsSnapshot snap = {0};
    uint64_t receivedMs = 0;
    uint64_t lastGoodMs = 0;

    sample(fd, ctx, &data, "\r\nPID\t0xA042\r\nSER#\tTEST-42\r\nFW\t0166"
           "\r\nV\t50000\r\nI\t1900\r\nVPV\t80000\r\nPPV\t100\r\nT\t-8");
    metrics_store_update(store, &data);
    metrics_store_get(store, &snap);
    check(snap.efficiency_pct == 95 && data.pv_current_a == 1.25 &&
          data.temperature_c == -8, "Aligned current and efficiency");
    receivedMs = data.fields[FIELD_VOLTAGE].monotonicMs;

    sample(fd, ctx, &data, "\r\nH20\t156\r\nCS\t199\r\nERR\t88");
    check(data.charge_state == CHARGE_STATE_UNKNOWN &&
          data.chargeStateRaw == 199 && data.error_code == 88 &&
          strcmp(data.serial, "TEST-42") == 0 &&
          strcmp(data.product_id, "0xA042") == 0 &&
          strcmp(data.firmware, "0166") == 0, "Identity and unknown codes");
    check(data.fields[FIELD_VOLTAGE].monotonicMs == receivedMs &&
          field_is_fresh(&data, FIELD_VOLTAGE, receivedMs + 4999) &&
          !field_is_fresh(&data, FIELD_VOLTAGE, receivedMs + 5000),
          "History traffic cannot refresh voltage");

    sample(fd, ctx, &data, "\r\nPPV\t105");
    metrics_store_update(store, &data);
    metrics_store_get(store, &snap);
    check(isnan(snap.efficiency_pct) && isnan(data.pv_current_a),
          "Never combine measurements from different frames");

    sample(fd, ctx, &data, "\r\nV\t50000\r\nI\t0\r\nVPV\t0\r\nPPV\t0");
    metrics_store_update(store, &data);
    metrics_store_get(store, &snap);
    check(data.fields[FIELD_CURRENT].valid && data.batt_current_a == 0 &&
          data.fields[FIELD_PV_POWER].valid && data.pv_power_w == 0 &&
          isnan(snap.efficiency_pct) && isnan(data.pv_current_a),
          "Zero generation with unavailable ratios");

    lastGoodMs = data.timestamp_ms;
    sample(fd, ctx, &data, "\r\nT\t---\r\nV\t 52\r\nI\t5.2\r\nVPV\t-1"
           "\r\nCS\t256\r\nERR\t-1\r\nPPV\t999999999999999999999999");
    check(data.timestamp_ms == lastGoodMs && !data.fields[FIELD_STATE].valid &&
          !data.fields[FIELD_ERROR].valid &&
          !data.fields[FIELD_VOLTAGE].valid &&
          !data.fields[FIELD_PV_POWER].valid &&
          !data.fields[FIELD_PV_VOLTAGE].valid &&
          !data.fields[FIELD_CURRENT].valid && isnan(data.temperature_c),
          "Bad signs, spaces, fractions, unavailable values and overflow");

    sample(fd, ctx, &data, "\r\nLOAD\tOFF\r\nRelay\tON\r\nIL\t0");
    check(data.load_output_available && !data.load_output_state &&
          data.relay_available && data.relay_state &&
          data.fields[FIELD_LOAD_CURRENT].valid && data.load_current_a == 0,
          "Load and relay support a real OFF and zero current");
    sample(fd, ctx, &data, "\r\nLOAD\t?\r\nRelay\t2\r\nIL\t---");
    check(!data.load_output_available && !data.relay_available &&
          !data.fields[FIELD_LOAD_CURRENT].valid,
          "Invalid switch values are unavailable");
}

static void alarms(int fd, VictronCtx *ctx, MetricsStore *store) {

    AlarmChecker checker = {0};
    ControllerData data = {0};
    MetricsSnapshot snap = {0};
    Config config = {
        .lowVoltageCrit = 44,
        .lowVoltageWarn = 46,
        .highTempWarn = 55,
        .highTempCrit = 65
    };
    int i = 0;

    require(alarms_init(&checker, &config, store) == 0, "Alarm init");
    sample(fd, ctx, &data, "\r\nV\t43000\r\nT\t70\r\nERR\t67");
    alarms_check(&checker, &data);
    alarms_check(&checker, &data);

    for (i = 0; i < 4; i++) {
        sample(fd, ctx, &data, "\r\nH19\t611");
        alarms_check(&checker, &data);
    }

    check(checker.low_volt_count == 1 && checker.high_temp_count == 1 &&
          checker.fault_count == 1, "Debounce counts only new field samples");

    for (i = 0; i < 2; i++) {
        sample(fd, ctx, &data, "\r\nV\t43000\r\nT\t70\r\nERR\t67");
        alarms_check(&checker, &data);
    }

    metrics_store_get(store, &snap);
    check(snap.active_alarm_count == 3, "Three fresh faults raise alarms");
    sample(fd, ctx, &data, "\r\nT\t---\r\nERR\tbad\r\nH19\t614");
    alarms_check(&checker, &data);
    metrics_store_get(store, &snap);
    check(snap.active_alarm_count == 3,
          "Unavailable values cannot clear alarms");

    sample(fd, ctx, &data, "\r\nV\t43000\r\nT\t70\r\nERR\t67");
    alarms_check(&checker, &data);
    check(events[SEVERITY_CRITICAL] == 3 && events[SEVERITY_OK] == 0,
          "A repeated fault does not send another notification");

    sample(fd, ctx, &data, "\r\nV\t45000");
    alarms_check(&checker, &data);
    check(events[SEVERITY_WARN] == 1,
          "A change from critical to warning produces one notification");

    sample(fd, ctx, &data, "\r\nV\t51000\r\nT\t22\r\nERR\t0");
    alarms_check(&checker, &data);
    metrics_store_get(store, &snap);
    check(!snap.active_alarm_count, "Fresh healthy readings clear alarms");
    check(events[SEVERITY_OK] == 3, "Each alarm sends one clear");
}

int main(void) {

    VictronCtx ctx = {0};
    MetricsStore store = {0};
    int fd = open_peer(&ctx);

    require(metrics_store_init(&store) == 0, "Store init");
    measurements(fd, &ctx, &store);
    alarms(fd, &ctx, &store);
    metrics_store_free(&store);
    victron_close(&ctx);
    close(fd);

    return 0;
}
