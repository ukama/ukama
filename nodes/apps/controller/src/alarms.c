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

/* A new serial session starts its own frame and sample sequence.
 * Keep the communication alarm until the first verified reading. */
void alarms_reset_samples(AlarmChecker *checker) {

    if (!checker) {
        return;
    }

    checker->lastFrame = 0;
    checker->low_volt_count = 0;
    checker->high_temp_count = 0;
    checker->fault_count = 0;
}

static void update_alarm(AlarmChecker *checker, AlarmType type, int *count,
                         Severity severity, const char *message) {

    char cleared[128] = {0};
    bool changed = false;

    if (severity == SEVERITY_OK) {
        *count = 0;
        changed = metrics_store_clear_alarm(checker->store, type);
        if (changed) {
            snprintf(cleared, sizeof(cleared), "Cleared: %s",
                     alarm_type_str(type));
            message = cleared;
        }
    } else {
        if (*count < checker->debounce_samples) {
            (*count)++;
        }
        if (*count == checker->debounce_samples) {
            changed = metrics_store_set_alarm(checker->store, type,
                                              severity, message);
        }
    }

    if (changed) {
        alarms_send_notification(checker->config, type, severity, message);
    }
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
    }

    update_alarm(checker, ALARM_LOW_BATTERY_VOLTAGE, &checker->low_volt_count,
                 severity, msg);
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
    }

    update_alarm(checker, ALARM_HIGH_TEMPERATURE, &checker->high_temp_count,
                 severity, msg);
}

static void check_fault(AlarmChecker *checker, uint32_t errorCode) {

    Severity severity = SEVERITY_OK;
    char msg[128] = {0};

    if (errorCode) {
        severity = SEVERITY_CRITICAL;
        snprintf(msg, sizeof(msg), "Controller error: %s (code %u)",
                 error_code_str(errorCode), errorCode);
    }

    update_alarm(checker, ALARM_CONTROLLER_FAULT, &checker->fault_count,
                 severity, msg);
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

    update_alarm(checker, ALARM_COMMUNICATION_LOST, &checker->comm_fail_count,
                 commOk ? SEVERITY_OK : SEVERITY_CRITICAL, msg);
}
