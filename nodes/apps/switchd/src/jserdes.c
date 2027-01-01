/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <jansson.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "jserdes.h"
#include "driver.h"
#include "json_types.h"
#include "utils.h"

static bool load_request_json(const URequest *request, JsonObj **json) {

    JsonErrObj err;

    if (request == NULL || json == NULL ||
        request->binary_body == NULL || request->binary_body_length == 0) {
        return false;
    }

    memset(&err, 0, sizeof(err));

    *json = json_loadb((const char *)request->binary_body,
                       request->binary_body_length,
                       0,
                       &err);

    return (*json != NULL);
}

bool json_deserialize_port_request(const URequest *request,
                                   SwitchdOperationType type,
                                   SwitchPolicyAction *action,
                                   int *offMs, int64_t *cycleId) {

    JsonObj *json = NULL;
    JsonObj *source = NULL;
    JsonObj *value = NULL;
    JsonObj *duration = NULL;
    json_int_t delay = 0;
    json_int_t id = 0;
    size_t fields = 1;
    bool valid = false;

    if (!request || !request->binary_body || !action || !offMs || !cycleId) {
        return false;
    }
    json = json_loadb((const char *)request->binary_body,
                      request->binary_body_length, JSON_REJECT_DUPLICATES, NULL);
    if (!json_is_object(json)) {
        goto done;
    }

    /* Accept legacy source metadata. It never authorizes a command. */
    source = json_object_get(json, JTAG_SOURCE);
    if (source) {
        if (!json_is_string(source)) {
            goto done;
        }
        fields++;
    }

    switch (type) {
    case SWITCHD_OP_PORT_ADMIN_SET:
        value = json_object_get(json, JTAG_UP);
        if (!json_is_boolean(value)) {
            goto done;
        }
        *action = json_is_true(value) ? SWITCH_POLICY_ACTION_ADMIN_UP :
                                        SWITCH_POLICY_ACTION_ADMIN_DOWN;
        break;
    case SWITCHD_OP_PORT_POE_SET:
        value = json_object_get(json, JTAG_ON);
        if (!json_is_boolean(value)) {
            goto done;
        }
        *action = json_is_true(value) ? SWITCH_POLICY_ACTION_POE_ON :
                                        SWITCH_POLICY_ACTION_POE_OFF;
        break;
    case SWITCHD_OP_PORT_POE_CYCLE:
        duration = json_object_get(json, JTAG_OFF_MS);
        id = json_integer_value(json_object_get(json, "request_id"));
        delay = duration ? json_integer_value(duration) : *offMs;
        if (id <= 0 || delay < 100 || delay > 30000) {
            goto done;
        }
        fields += duration ? 1 : 0;
        *action = SWITCH_POLICY_ACTION_POE_CYCLE;
        *cycleId = id;
        *offMs = (int)delay;
        break;
    default:
        goto done;
    }
    valid = json_object_size(json) == fields;

done:
    json_decref(json);
    return valid;
}

bool json_deserialize_firmware_stage_request(const URequest *request,
                                             char *path,
                                             size_t pathLen,
                                             char *version,
                                             size_t versionLen,
                                             char *sha256,
                                             size_t sha256Len) {

    JsonObj *json;
    JsonObj *entry;
    const char *value;

    if (path == NULL || version == NULL || sha256 == NULL) {
        return false;
    }

    path[0] = '\0';
    version[0] = '\0';
    sha256[0] = '\0';

    json = NULL;
    if (!load_request_json(request, &json)) {
        return false;
    }

    entry = json_object_get(json, JTAG_PATH);
    if (entry == NULL || !json_is_string(entry)) {
        json_free(&json);
        return false;
    }

    value = json_string_value(entry);
    snprintf(path, pathLen, "%s", value ? value : "");

    entry = json_object_get(json, JTAG_VERSION);
    if (entry && json_is_string(entry)) {
        value = json_string_value(entry);
        snprintf(version, versionLen, "%s", value ? value : "");
    }

    entry = json_object_get(json, JTAG_SHA256);
    if (entry && json_is_string(entry)) {
        value = json_string_value(entry);
        snprintf(sha256, sha256Len, "%s", value ? value : "");
    }

    json_free(&json);

    return true;
}

static const char *alarm_name(const SwitchAlarm *alarm) {

    if (alarm == NULL) {
        return "switch.alarm";
    }

    switch (alarm->code) {
    case SWITCHD_ALARM_SWITCH_UNREACHABLE:
        return "switch.unreachable";

    case SWITCHD_ALARM_SWITCH_RECOVERED:
        return "switch.recovered";

    case SWITCHD_ALARM_PORT_LINK_DOWN:
        return "switch.port.link_down";

    case SWITCHD_ALARM_PORT_POE_OFF:
        return "switch.port.poe_off";

    case SWITCHD_ALARM_PORT_POE_FAULT:
        return "switch.port.poe_fault";

    case SWITCHD_ALARM_HIGH_SYSTEM_TEMP:
        return "switch.system.high_temperature";

    case SWITCHD_ALARM_HIGH_AMBIENT_TEMP:
        return "switch.ambient.high_temperature";

    case SWITCHD_ALARM_FIRMWARE_FAILED:
        return "switch.firmware.failed";

    case SWITCHD_ALARM_FIRMWARE_DONE:
        return "switch.firmware.done";

    default:
        return "switch.alarm";
    }
}

static const char *alarm_module(const SwitchAlarm *alarm) {

    if (alarm == NULL || alarm->resource[0] == '\0') {
        return "switch";
    }

    if (strncmp(alarm->resource, "port", 4) == 0) {
        return "port";
    }

    return alarm->resource;
}

bool json_serialize_alarm_notification(JsonObj **json,
                                       const char *serviceName,
                                       const SwitchAlarm *alarm,
                                       bool clear) {

    if (json == NULL ||
        serviceName == NULL ||
        alarm == NULL) {
        return false;
    }

    *json = json_object();
    if (*json == NULL) {
        return false;
    }

    json_object_set_new(*json,
                        "service_name",
                        json_string(serviceName));

    json_object_set_new(*json,
                        "severity",
                        json_string(alarm_severity_to_str(alarm->severity)));

    json_object_set_new(*json,
                        "time",
                        json_integer(time(NULL)));

    json_object_set_new(*json,
                        "module",
                        json_string(alarm_module(alarm)));

    json_object_set_new(*json,
                        "device",
                        json_string(alarm->resource));

    json_object_set_new(*json,
                        "name",
                        json_string(alarm_name(alarm)));

    json_object_set_new(*json,
                        "value",
                        json_string(clear ? "clear" : "active"));

    json_object_set_new(*json,
                        "units",
                        json_string(""));

    json_object_set_new(*json,
                        "details",
                        json_string(alarm->text));

    return true;
}

static JsonObj *capability(bool fresh, bool value) {

    return fresh ? json_boolean(value) : json_null();
}

JsonObj *json_serialize_switch_capabilities(const SwitchdContext *ctx) {

    JsonObj *json = json_object();
    bool fresh = ctx->snapshot.info.fresh;

    json_object_set_new(json,
                        "supportsPortAdmin",
                        capability(fresh, ctx->caps.supportsPortAdmin));
    json_object_set_new(json,
                        "supportsPoeControl",
                        capability(fresh, ctx->caps.supportsPoeControl));
    json_object_set_new(json,
                        "supportsPoeCycle",
                        capability(fresh, ctx->caps.supportsPoeCycle));
    json_object_set_new(json,
                        "supportsPortCounters",
                        capability(fresh, ctx->caps.supportsPortCounters));
    json_object_set_new(json,
                        "supportsPowerMetrics",
                        capability(fresh, ctx->caps.supportsPowerMetrics));
    json_object_set_new(json,
                        "supportsSystemMetrics",
                        capability(fresh, ctx->caps.supportsSystemMetrics));
    json_object_set_new(json,
                        "supportsFirmwareUpdate",
                        capability(fresh, ctx->caps.supportsFirmwareUpdate));
    json_object_set_new(json,
                        "supportsSaveConfig",
                        capability(fresh, ctx->caps.supportsSaveConfig));
    json_object_set_new(json, "maxPorts",
                        fresh ? json_integer(ctx->caps.maxPorts) : json_null());

    return json;
}

JsonObj *json_serialize_firmware(const SwitchdContext *ctx) {

    JsonObj *json;

    json = json_object();
    json_object_set_new(json, JTAG_PATH, json_string(ctx->fw.path));
    json_object_set_new(json,
                        JTAG_VERSION,
                        json_string(ctx->fw.version));
    json_object_set_new(json, JTAG_SHA256, json_string(ctx->fw.sha256));
    json_object_set_new(json,
                        "tftpFilename",
                        json_string(ctx->fw.tftpFilename));
    json_object_set_new(json, "size", json_integer(ctx->fw.size));
    json_object_set_new(json,
                        JTAG_STATE,
                        json_string(fw_state_to_str(ctx->fw.state)));
    json_object_set_new(json,
                        "executeStatus",
                        json_integer(ctx->fw.executeStatus));
    json_object_set_new(json, JTAG_DETAIL, json_string(ctx->fw.detail));
    json_object_set_new(json, "stagedAt", json_integer(ctx->fw.stagedAt));
    json_object_set_new(json, "updatedAt", json_integer(ctx->fw.updatedAt));

    return json;
}

JsonObj *json_serialize_active_alarms(const SwitchdContext *ctx) {

    JsonObj *json;
    JsonObj *alarm;
    size_t i;

    json = json_array();

    for (i = 0; i < ctx->alarmCount; i++) {
        if (!ctx->alarms[i].active) {
            continue;
        }

        alarm = json_object();
        json_object_set_new(alarm, JTAG_CODE, json_integer(ctx->alarms[i].code));
        json_object_set_new(alarm,
                            JTAG_SEVERITY,
                            json_string(alarm_severity_to_str(
                                ctx->alarms[i].severity)));
        json_object_set_new(alarm,
                            JTAG_RESOURCE,
                            json_string(ctx->alarms[i].resource));
        json_object_set_new(alarm, JTAG_TEXT, json_string(ctx->alarms[i].text));
        json_array_append_new(json, alarm);
    }

    return json;
}

JsonObj *json_serialize_status(const SwitchdContext *ctx) {

    JsonObj *json;
    JsonObj *switchd;
    JsonObj *operation;

    json = json_object();

    switchd = json_object();
    json_object_set_new(switchd,
                        JTAG_STATE,
                        json_string(state_to_str(ctx->state)));
    json_object_set_new(switchd,
                        JTAG_DRIVER,
                        json_string(ctx->driver ? ctx->driver->name : ""));
    json_object_set_new(switchd,
                        JTAG_REACHABLE,
                        json_boolean(ctx->info.reachable));
    json_object_set_new(switchd,
                        JTAG_UPDATE_IN_PROGRESS,
                        json_boolean(ctx->fw.state == SWITCHD_FW_APPLYING ||
                                     ctx->fw.state == SWITCHD_FW_RECONNECTING ||
                                     ctx->fw.state == SWITCHD_FW_VERIFYING));
    json_object_set_new(json, JTAG_SWITCHD, switchd);

    operation = json_object();
    json_object_set_new(operation, JTAG_ID, json_integer(ctx->op.id));
    json_object_set_new(operation,
                        JTAG_TYPE,
                        json_string(op_type_to_str(ctx->op.type)));
    json_object_set_new(operation,
                        JTAG_STATE,
                        json_string(op_state_to_str(ctx->op.state)));
    json_object_set_new(operation,
                        JTAG_PROGRESS,
                        json_integer(ctx->op.progress));
    json_object_set_new(operation,
                        JTAG_DETAIL,
                        json_string(ctx->op.detail));
    json_object_set_new(json, JTAG_OPERATION, operation);

    json_object_set_new(json, JTAG_SWITCH, json_serialize_switch_info(ctx));
    json_object_set_new(json, JTAG_ALARMS, json_serialize_active_alarms(ctx));

    return json;
}

void json_free(JsonObj **json) {

    if (json && *json) {
        json_decref(*json);
        *json = NULL;
    }
}
