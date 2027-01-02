/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <math.h>
#include <string.h>

#include "jserdes.h"
#include "driver.h"
#include "time_util.h"
#include "json_types.h"
#include "usys_log.h"

void json_log(json_t *json) {

    char *str;

    str = json_dumps(json, 0);
    if (str) {
        log_debug("json str: %s", str);
        free(str);
    }
}


static bool get_json_entry(json_t *json, char *key, json_type type,
                           char **strValue, int *intValue,
                           double *doubleValue) {

    json_t *jEntry;

    if (json == NULL || key == NULL) return USYS_FALSE;

    jEntry = json_object_get(json, key);
    if (jEntry == NULL) {
        log_error("Missing %s key in json", key);
        return USYS_FALSE;
    }

    switch (type) {
    case (JSON_STRING):
        *strValue = strdup(json_string_value(jEntry));
        break;
    case (JSON_INTEGER):
        *intValue = (int)json_integer_value(jEntry);
        break;
    case (JSON_REAL):
        *doubleValue = json_real_value(jEntry);
        break;
    default:
        log_error("Invalid type for json key-value: %d", type);
        return USYS_FALSE;
    }

    return USYS_TRUE;
}

static bool link_healthy(const MetricsSnapshot *snap, uint64_t nowMs) {

    return snap->data.comm_ok && nowMs >= snap->lastGoodMonoMs &&
           nowMs - snap->lastGoodMonoMs < CONTROLLER_MAX_AGE_MS;
}

static const char *link_state(const MetricsSnapshot *snap, uint64_t nowMs) {

    switch (snap->linkState) {
    case LINK_ONLINE:
        return link_healthy(snap, nowMs) ? "online" : "stale";
    case LINK_MAINTENANCE:
        return "maintenance";
    case LINK_STALE:
        return "stale";
    case LINK_VERIFYING:
        return "verifying";
    case LINK_IDENTITY_MISMATCH:
        return "identity_mismatch";
    default:
        return "offline";
    }
}

static json_t *sample_info(const MetricsSnapshot *snap, uint64_t nowMs) {

    const ControllerData *data = &snap->data;

    return json_pack("{s:I,s:I,s:I,s:b}",
                     JSON_KEY_TIMESTAMP_MS, (json_int_t)data->timestamp_ms,
                     JSON_KEY_LAST_FRAME_MS, (json_int_t)data->lastFrameMs,
                     JSON_KEY_LAST_ATTEMPT_MS, (json_int_t)snap->lastAttemptMs,
                     JSON_KEY_COMM_OK, link_healthy(snap, nowMs));
}

static void add_diagnostics(json_t *obj, const MetricsSnapshot *snap,
                            uint64_t nowMs) {

    json_t *info = NULL;
    json_t *age = json_null();

    if (snap->lastGoodMonoMs && nowMs >= snap->lastGoodMonoMs) {
        age = json_integer((json_int_t)(nowMs - snap->lastGoodMonoMs));
    }
    json_object_set_new(obj, "last_good_age_ms", age);

    info = json_pack("{s:s,s:s,s:s,s:I,s:I,s:I,s:I}",
                     "link_state", link_state(snap, nowMs),
                     "device", snap->device,
                     "last_error", snap->lastError,
                     "reconnects", (json_int_t)snap->reconnects,
                     "total_samples", (json_int_t)snap->total_samples,
                     "failed_samples", (json_int_t)snap->failed_samples,
                     "consecutive_errors", (json_int_t)snap->consecutive_errors);
    json_object_set_new(obj, "diagnostics", info);
}

static json_t *reading(const ControllerData *data, ControllerField field,
                       double value, uint64_t nowMs) {

    if (!field_is_fresh(data, field, nowMs) || !isfinite(value)) {
        return json_null();
    }

    return json_real(value);
}

json_t *json_serialize_status(const MetricsSnapshot *snap) {

    const ControllerData *data = NULL;
    json_t *obj = NULL;
    json_t *solar = NULL;
    json_t *battery = NULL;
    json_t *ctrl = NULL;
    uint64_t nowMs = time_monotonic_ms();
    const char *state = NULL;
    const char *error = NULL;

    if (!snap) {
        return NULL;
    }

    data = &snap->data;
    obj = sample_info(snap, nowMs);
    add_diagnostics(obj, snap, nowMs);
    solar = json_object();
    battery = json_object();
    ctrl = json_object();

    json_object_set_new(obj, JSON_KEY_COMM_ERRORS,
                        json_integer(data->comm_errors));

    if (field_is_fresh(data, FIELD_STATE, nowMs)) {
        state = charge_state_str(data->charge_state);
        json_object_set_new(obj, JSON_KEY_CHARGE_STATE, json_string(state));
        json_object_set_new(obj, JSON_KEY_CHARGE_STATE_RAW,
                            json_integer(data->chargeStateRaw));
    } else {
        json_object_set_new(obj, JSON_KEY_CHARGE_STATE, json_null());
        json_object_set_new(obj, JSON_KEY_CHARGE_STATE_RAW, json_null());
    }

    if (field_is_fresh(data, FIELD_ERROR, nowMs)) {
        error = error_code_str(data->error_code);
        json_object_set_new(obj, JSON_KEY_ERROR_CODE,
                            json_integer(data->error_code));
        json_object_set_new(obj, JSON_KEY_ERROR_STR, json_string(error));
    } else {
        json_object_set_new(obj, JSON_KEY_ERROR_CODE, json_null());
        json_object_set_new(obj, JSON_KEY_ERROR_STR, json_null());
    }

    json_object_set_new(obj, JSON_KEY_OVERALL_SEVERITY,
                        json_string(severity_str(snap->overall_severity)));
    json_object_set_new(obj, JSON_KEY_ACTIVE_ALARM_COUNT,
                        json_integer(snap->active_alarm_count));

    if (data->firmware[0]) {
        json_object_set_new(obj, JSON_KEY_FIRMWARE,
                            json_string(data->firmware));
    }
    if (data->serial[0]) {
        json_object_set_new(obj, JSON_KEY_SERIAL, json_string(data->serial));
    }
    if (data->product_id[0]) {
        json_object_set_new(obj, JSON_KEY_PRODUCT_ID,
                            json_string(data->product_id));
    }

    json_object_set_new(solar, JSON_KEY_VOLTAGE_V,
        reading(data, FIELD_PV_VOLTAGE, data->pv_voltage_v, nowMs));
    json_object_set_new(solar, JSON_KEY_CURRENT_A,
        reading(data, FIELD_PV_POWER, data->pv_current_a, nowMs));
    json_object_set_new(solar, JSON_KEY_POWER_W,
        reading(data, FIELD_PV_POWER, data->pv_power_w, nowMs));
    json_object_set_new(solar, JSON_KEY_YIELD_TODAY_KWH,
        reading(data, FIELD_YIELD_TODAY, data->yield_today_kwh, nowMs));
    json_object_set_new(solar, JSON_KEY_YIELD_TOTAL_KWH,
        reading(data, FIELD_YIELD_TOTAL, data->yield_total_kwh, nowMs));
    json_object_set_new(obj, JSON_KEY_SOLAR, solar);

    json_object_set_new(battery, JSON_KEY_VOLTAGE_V,
        reading(data, FIELD_VOLTAGE, data->batt_voltage_v, nowMs));

    /* Deprecated alias. This value is the charger output at its terminals. */
    json_object_set_new(battery, JSON_KEY_CURRENT_A,
        reading(data, FIELD_CURRENT, data->batt_current_a, nowMs));
    json_object_set_new(obj, JSON_KEY_BATTERY, battery);

    json_object_set_new(ctrl, JSON_KEY_MPPT_OUTPUT_CURRENT,
        reading(data, FIELD_CURRENT, data->batt_current_a, nowMs));
    json_object_set_new(ctrl, JSON_KEY_EFFICIENCY_PCT,
        reading(data, FIELD_PV_POWER, snap->efficiency_pct, nowMs));

    if (field_is_fresh(data, FIELD_TEMPERATURE, nowMs)) {
        json_object_set_new(ctrl, JSON_KEY_TEMPERATURE_C,
                            json_real(data->temperature_c));
    }
    if (field_is_fresh(data, FIELD_RELAY, nowMs)) {
        json_object_set_new(ctrl, JSON_KEY_RELAY_ON,
                            json_boolean(data->relay_state));
    }
    if (field_is_fresh(data, FIELD_LOAD, nowMs)) {
        json_object_set_new(ctrl, JSON_KEY_LOAD_OUTPUT_ON,
                            json_boolean(data->load_output_state));
    }
    if (field_is_fresh(data, FIELD_LOAD_CURRENT, nowMs)) {
        json_object_set_new(ctrl, JSON_KEY_LOAD_CURRENT_A,
                            json_real(data->load_current_a));
    }
    json_object_set_new(obj, JSON_KEY_CONTROLLER, ctrl);

    return obj;
}

typedef struct {
    ControllerField field;
    const char *name;
    const char *unit;
    double value;
} Metric;

static void add_measurements(json_t *metrics, const MetricsSnapshot *snap,
                             uint64_t nowMs) {

    const ControllerData *data = &snap->data;
    const Metric readings[] = {
        {FIELD_PV_VOLTAGE, JSON_METRIC_SOLAR_PANEL_VOLTAGE,
            JSON_UNIT_V, data->pv_voltage_v},
        {FIELD_PV_POWER, JSON_METRIC_SOLAR_PANEL_CURRENT,
            JSON_UNIT_A, data->pv_current_a},
        {FIELD_PV_POWER, JSON_METRIC_SOLAR_PANEL_POWER,
            JSON_UNIT_W, data->pv_power_w},
        {FIELD_YIELD_TODAY, JSON_METRIC_SOLAR_YIELD_TODAY,
            JSON_UNIT_KWH, data->yield_today_kwh},
        {FIELD_YIELD_TOTAL, JSON_METRIC_SOLAR_YIELD_TOTAL,
            JSON_UNIT_KWH, data->yield_total_kwh},
        {FIELD_VOLTAGE, JSON_METRIC_BATTERY_VOLTAGE,
            JSON_UNIT_V, data->batt_voltage_v},
        {FIELD_CURRENT, JSON_METRIC_MPPT_OUTPUT_CURRENT,
            JSON_UNIT_A, data->batt_current_a},
        {FIELD_PV_POWER, JSON_METRIC_MPPT_EFFICIENCY,
            JSON_UNIT_PERCENT, snap->efficiency_pct},
        {FIELD_TEMPERATURE, JSON_METRIC_CONTROLLER_TEMPERATURE,
            JSON_UNIT_C, data->temperature_c},
        {FIELD_LOAD_CURRENT, JSON_METRIC_LOAD_CURRENT,
            JSON_UNIT_A, data->load_current_a}
    };
    const FieldStamp *stamp = NULL;
    const Metric *metric = NULL;
    json_t *item = NULL;
    size_t i = 0;

    for (i = 0; i < sizeof(readings) / sizeof(readings[0]); i++) {
        metric = &readings[i];
        if (!field_is_fresh(data, metric->field, nowMs) ||
            !isfinite(metric->value)) {
            continue;
        }

        stamp = &data->fields[metric->field];
        item = json_pack("{s:s,s:f,s:s,s:s,s:I,s:I,s:i}",
                         JSON_KEY_NAME, metric->name,
                         JSON_KEY_VALUE, metric->value,
                         JSON_KEY_UNIT, metric->unit,
                         "quality", "valid",
                         "observed_ms", (json_int_t)stamp->observedMs,
                         "age_ms", (json_int_t)(nowMs - stamp->monotonicMs),
                         "max_age_ms", CONTROLLER_MAX_AGE_MS);
        if (item) {
            json_array_append_new(metrics, item);
        }
    }
}

json_t *json_serialize_metrics(const MetricsSnapshot *snap,
                               const char *nodeId) {

    json_t *obj = NULL;
    json_t *metrics = NULL;
    uint64_t nowMs = time_monotonic_ms();

    if (!snap) {
        return NULL;
    }

    obj = sample_info(snap, nowMs);
    metrics = json_array();

    if (nodeId) {
        json_object_set_new(obj, JSON_KEY_NODE_ID, json_string(nodeId));
    }

    add_measurements(metrics, snap, nowMs);
    json_object_set_new(obj, JSON_KEY_METRICS, metrics);

    return obj;
}

json_t *json_serialize_alarms(const AlarmRecord *alarms, int count) {
    json_t *arr = json_array();

    for (int i = 0; i < count; i++) {
        const AlarmRecord *a = &alarms[i];
        json_t *item = json_object();

        json_object_set_new(item, JSON_KEY_TYPE,
                            json_string(alarm_type_str(a->type)));
        json_object_set_new(item, JSON_KEY_SEVERITY,
                            json_string(severity_str(a->severity)));
        json_object_set_new(item, JSON_KEY_ACTIVE,
                            json_boolean(a->active));
        json_object_set_new(item, JSON_KEY_TIMESTAMP_MS,
                            json_integer((json_int_t)a->timestamp_ms));
        json_object_set_new(item, JSON_KEY_MESSAGE,
                            json_string(a->message));

        json_array_append_new(arr, item);
    }

    return arr;
}

json_t *json_serialize_alarm_notification(const Config *config,
                                          AlarmType type,
                                          Severity severity,
                                          const char *message) {
    json_t *obj = json_object();

    json_object_set_new(obj, JSON_KEY_SERVICE,
                        json_string(JSON_VAL_SERVICE_CONTROLLERD));
    json_object_set_new(obj, JSON_KEY_NODE_ID,
                        json_string(config->nodeId ?
                                    config->nodeId : JSON_VAL_UNKNOWN));
    json_object_set_new(obj, JSON_KEY_TYPE,
                        json_string(alarm_type_str(type)));
    json_object_set_new(obj, JSON_KEY_SEVERITY,
                        json_string(severity_str(severity)));
    json_object_set_new(obj, JSON_KEY_MESSAGE,
                        json_string(message ? message : ""));

    return obj;
}

int json_deserialize_voltage_request(json_t *json, double *voltage_v) {
    json_t *val;

    if (!json || !voltage_v) return -1;

    val = json_object_get(json, JSON_KEY_VOLTAGE_V);
    if (!val || !json_is_number(val)) {
        usys_log_error("jserdes: missing or invalid '%s' field",
                       JSON_KEY_VOLTAGE_V);
        return -1;
    }

    *voltage_v = json_number_value(val);
    return 0;
}

int json_deserialize_relay_request(json_t *json, bool *state) {
    json_t *val;

    if (!json || !state) return -1;

    val = json_object_get(json, JSON_KEY_STATE);
    if (!val || !json_is_boolean(val)) {
        usys_log_error("jserdes: missing or invalid '%s' field",
                       JSON_KEY_STATE);
        return -1;
    }

    *state = json_boolean_value(val);
    return 0;
}

bool json_deserialize_node_info(char **data,
                                int  *iData,
                                char *tag,
                                json_type type,
                                json_t *json) {

    json_t *jNodeInfo;

    if (json == NULL) return USYS_FALSE;

    jNodeInfo = json_object_get(json, JTAG_NODE_INFO);
    if (jNodeInfo == NULL) {
        log_error("Missing mandatory %s from JSON", JTAG_NODE_INFO);
        return USYS_FALSE;
    }

    if (get_json_entry(jNodeInfo, tag, type, data, iData, NULL) == USYS_FALSE) {
        log_error("Error deserializing node info. tag: %s", tag);
        json_log(json);
        *data = NULL;
        return USYS_FALSE;
    }

    return USYS_TRUE;
}
