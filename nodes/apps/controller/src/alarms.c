/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <string.h>

#include "alarms.h"
#include "web_client.h"

#define DEBOUNCE_COUNT 3  /* Number of consecutive samples to trigger alarm */

int alarms_init(AlarmChecker *checker, const Config *config,
                MetricsStore *store) {

    if (!checker || !config || !store) {
        return -1;
    }

    memset(checker, 0, sizeof(*checker));
    checker->config           = config;
    checker->store            = store;
    checker->debounce_samples = DEBOUNCE_COUNT;

    return 0;
}

static bool updated(const ControllerData *data, ControllerField field) {

    const FieldStamp *stamp = &data->fields[field];

    return stamp->valid && stamp->frame == data->frame;
}

static void check_voltage(AlarmChecker *checker, double voltage) {

    const Config *cfg = checker->config;
    Severity severity = SEVERITY_OK;
    char msg[128] = {0};

    if (voltage <= 0) {
        return;
    }

    if (voltage < cfg->lowVoltageCrit) {
        severity = SEVERITY_CRITICAL;
        snprintf(msg, sizeof(msg), "Battery voltage critical: %.2fV < %.2fV",
                 voltage, cfg->lowVoltageCrit);
    } else if (voltage < cfg->lowVoltageWarn) {
        severity = SEVERITY_WARN;
        snprintf(msg, sizeof(msg), "Battery voltage low: %.2fV < %.2fV",
                 voltage, cfg->lowVoltageWarn);
    } else {
        checker->low_volt_count = 0;
        metrics_store_clear_alarm(checker->store, ALARM_LOW_BATTERY_VOLTAGE);
        return;
    }

    if (checker->low_volt_count < checker->debounce_samples) {
        checker->low_volt_count++;
    }

    if (checker->low_volt_count == checker->debounce_samples) {
        metrics_store_set_alarm(checker->store, ALARM_LOW_BATTERY_VOLTAGE,
                                severity, msg);
        if (severity == SEVERITY_CRITICAL) {
            alarms_send_notification(cfg, ALARM_LOW_BATTERY_VOLTAGE,
                                     severity, msg);
        }
    }
}

static void check_temperature(AlarmChecker *checker, double temperature) {

    const Config *cfg = checker->config;
    Severity severity = SEVERITY_OK;
    char msg[128] = {0};

    if (temperature > cfg->highTempCrit) {
        severity = SEVERITY_CRITICAL;
        snprintf(msg, sizeof(msg), "Temperature critical: %.1f°C > %.1f°C",
                 temperature, cfg->highTempCrit);
    } else if (temperature > cfg->highTempWarn) {
        severity = SEVERITY_WARN;
        snprintf(msg, sizeof(msg), "Temperature high: %.1f°C > %.1f°C",
                 temperature, cfg->highTempWarn);
    } else {
        checker->high_temp_count = 0;
        metrics_store_clear_alarm(checker->store, ALARM_HIGH_TEMPERATURE);
        return;
    }

    if (checker->high_temp_count < checker->debounce_samples) {
        checker->high_temp_count++;
    }

    if (checker->high_temp_count == checker->debounce_samples) {
        metrics_store_set_alarm(checker->store, ALARM_HIGH_TEMPERATURE,
                                severity, msg);
        if (severity == SEVERITY_CRITICAL) {
            alarms_send_notification(cfg, ALARM_HIGH_TEMPERATURE,
                                     severity, msg);
        }
    }
}

static void check_fault(AlarmChecker *checker, uint32_t errorCode) {

    char msg[128] = {0};

    if (!errorCode) {
        checker->fault_count = 0;
        metrics_store_clear_alarm(checker->store, ALARM_CONTROLLER_FAULT);
        return;
    }

    if (checker->fault_count < checker->debounce_samples) {
        checker->fault_count++;
    }

    if (checker->fault_count == checker->debounce_samples) {
        snprintf(msg, sizeof(msg), "Controller error: %s (code %u)",
                 error_code_str(errorCode), errorCode);
        metrics_store_set_alarm(checker->store, ALARM_CONTROLLER_FAULT,
                                SEVERITY_CRITICAL, msg);
        alarms_send_notification(checker->config, ALARM_CONTROLLER_FAULT,
                                 SEVERITY_CRITICAL, msg);
    }
}

void alarms_check(AlarmChecker *checker, const ControllerData *data) {

    if (!checker || !checker->config || !checker->store || !data ||
        !data->comm_ok || checker->lastFrame == data->frame) {
        return;
    }

    checker->lastFrame = data->frame;

    if (updated(data, FIELD_VOLTAGE)) {
        check_voltage(checker, data->batt_voltage_v);
    }
    if (updated(data, FIELD_TEMPERATURE)) {
        check_temperature(checker, data->temperature_c);
    }
    if (updated(data, FIELD_ERROR)) {
        check_fault(checker, data->error_code);
    }

    alarms_check_comm_failure(checker, true);
}

void alarms_check_comm_failure(AlarmChecker *checker, bool commOk) {

    const char *msg = "Communication lost with charge controller";

    if (!checker || !checker->config || !checker->store) {
        return;
    }

    if (commOk) {
        checker->comm_fail_count = 0;
        metrics_store_clear_alarm(checker->store, ALARM_COMMUNICATION_LOST);
        return;
    }

    if (checker->comm_fail_count < checker->debounce_samples) {
        checker->comm_fail_count++;
    }

    if (checker->comm_fail_count == checker->debounce_samples) {
        metrics_store_set_alarm(checker->store, ALARM_COMMUNICATION_LOST,
                                SEVERITY_CRITICAL, msg);
        alarms_send_notification(checker->config, ALARM_COMMUNICATION_LOST,
                                 SEVERITY_CRITICAL, msg);
    }
}
