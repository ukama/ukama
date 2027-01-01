/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>

#include "alarms.h"
#include "battery_limits.h"
#include "batteryd.h"
#include "jserdes.h"

typedef struct {
    const char *name;
    const char *unit;
    BatteryGroup group;
    double value;
    bool flag;
} Metric;

static const char *quality_name(Quality quality) {

    static const char *const names[] = {
        "unknown", "valid", "invalid", "stale", "unsupported"
    };

    return names[quality];
}

static const char *link_state(CanState state) {

    static const char *const names[] = {
        "offline", "online", "bus_off", "stopped"
    };

    return names[state];
}

static json_t *sample_info(const BatterySnapshot *snap, const Config *config) {

    const char *manufacturer = NULL;
    const char *boot = config->bootId[0] ? config->bootId : NULL;

    if (snap->samples[GROUP_VENDOR].quality == QUALITY_VALID) {
        manufacturer = "PYLON";
    }

    return json_pack("{s:i,s:s?,s:s,s:s,s:I,s:I,s:s,s:s,s:b,s:b,"
                     "s:s,s:b,s:s?,s:b,s:b,s:b,s:b}",
                     "schema_version", 1,
                     "boot_id", boot,
                     "instance_id", config->instanceId,
                     "node_id", config->nodeId,
                     "seq", (json_int_t)snap->seq,
                     "connection_id", (json_int_t)snap->session,
                     "interface", config->interface,
                     "link_state", link_state(snap->state),
                     "comm_ok", battery_receiving(snap),
                     "complete", battery_complete(snap),
                     "profile", BATTERY_PROFILE,
                     "profile_mismatch", snap->profileMismatch,
                     "manufacturer", manufacturer,
                     "profile_qualified", false,
                     "current_direction_verified", false,
                     "control_available", false,
                     "application_tx_enabled", false);
}

static void add_age(json_t *item, const BatterySnapshot *snap,
                    BatteryGroup group) {

    const BatterySample *sample = &snap->samples[group];
    bool known = sample->quality != QUALITY_UNKNOWN && sample->observedMs != 0;

    json_object_set_new(item, "quality",
                        json_string(quality_name(sample->quality)));
    json_object_set_new(item, "max_age_ms", json_integer(snap->maxAgeMs));
    json_object_set_new(item, "observed_ms", known ?
                        json_integer(sample->observedMs) : json_null());
    json_object_set_new(item, "age_ms", known ?
                        json_integer(snap->nowMs - sample->monotonicMs) :
                        json_null());
}

/* Only emit numeric metrics for usable values. Snapshot clients receive
 * an explicit null and a quality even when a particular CAN group is lost. */
static void add_readings(json_t *obj, const BatterySnapshot *snap,
                         Resource resource) {

    const BatteryReading *pack = &snap->samples[GROUP_PACK].data;
    const BatteryReading *soc = &snap->samples[GROUP_SOC].data;
    const BatteryReading *limits = &snap->samples[GROUP_LIMITS].data;
    const BatteryReading *alarms = &snap->samples[GROUP_ALARMS].data;
    uint8_t flags = snap->samples[GROUP_REQUESTS].data.requests;
    const Metric fields[] = {
        {"battery_voltage", "V", GROUP_PACK, pack->voltage, false},
        {"battery_current", "A", GROUP_PACK, pack->current, false},
        {"battery_power", "W", GROUP_PACK,
         pack->voltage * pack->current, false},
        {"battery_temperature", "C", GROUP_PACK, pack->temperature, false},
        {"battery_soc", "%", GROUP_SOC, soc->soc, false},
        {"battery_soh", "%", GROUP_SOC, soc->soh, false},
        {"module_count", "count", GROUP_ALARMS, alarms->modules, false},
        {"protection_mask", "mask", GROUP_ALARMS, alarms->protections, false},
        {"warning_mask", "mask", GROUP_ALARMS, alarms->warnings, false},
        {"charge_voltage_limit", "V", GROUP_LIMITS,
         limits->chargeVoltage, false},
        {"charge_current_limit", "A", GROUP_LIMITS,
         limits->chargeCurrent, false},
        {"discharge_current_limit", "A", GROUP_LIMITS,
         limits->dischargeCurrent, false},
        {"charge_enabled", "bool", GROUP_REQUESTS,
         flags & PYLON_CHARGE_ENABLE, true},
        {"discharge_enabled", "bool", GROUP_REQUESTS,
         flags & PYLON_DISCHARGE_ENABLE, true},
        {"force_charge_i", "bool", GROUP_REQUESTS,
         flags & PYLON_FORCE_CHARGE_I, true},
        {"force_charge_ii", "bool", GROUP_REQUESTS,
         flags & PYLON_FORCE_CHARGE_II, true},
        {"full_charge_requested", "bool", GROUP_REQUESTS,
         flags & PYLON_FULL_CHARGE, true}
    };
    const Metric *field = NULL;
    bool metrics = resource == RESOURCE_METRICS;
    bool valid = false;
    json_t *values = metrics ? json_array() : json_object();
    json_t *item = NULL;
    json_t *value = NULL;
    size_t i = 0;

    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        field = &fields[i];
        if (resource == RESOURCE_LIMITS && field->group != GROUP_LIMITS &&
            field->group != GROUP_REQUESTS) {
            continue;
        }
        valid = snap->samples[field->group].quality == QUALITY_VALID;
        if (!valid) {
            if (metrics) {
                continue;
            }
            value = json_null();
        } else if (field->flag) {
            value = metrics ? json_integer(field->value != 0) :
                    json_boolean(field->value != 0);
        } else {
            value = json_real(field->value);
        }

        item = json_pack("{s:o,s:s,s:s}", "value", value, "unit", field->unit,
                         "source", "can");
        add_age(item, snap, field->group);
        if (metrics) {
            json_object_set_new(item, "name", json_string(field->name));
            json_array_append_new(values, item);
        } else {
            json_object_set_new(values, field->name, item);
        }
    }
    json_object_set_new(obj, metrics ? "metrics" : "signals", values);
}

static void add_alarms(json_t *obj, const BatterySnapshot *snap) {

    unsigned i = 0;
    json_t *active = json_array();

    for (i = 0; alarm_name(i); i++) {
        if (snap->alarms & (1u << i)) {
            json_array_append_new(active,
                                  json_pack("{s:s,s:s}",
                                            "type", alarm_name(i),
                                            "severity", alarm_severity(i)));
        }
    }
    json_object_set_new(obj, "bms_alarm_quality",
                        json_string(quality_name(
                            snap->samples[GROUP_ALARMS].quality)));
    json_object_set_new(obj, "alarms", active);
}

static json_t *recent_frames(const BatterySnapshot *snap) {

    uint64_t start = snap->frames > TRACE_SIZE ? snap->frames - TRACE_SIZE : 0;
    uint64_t i = 0;
    const TraceEntry *entry = NULL;
    const struct can_frame *frame = NULL;
    char bytes[2 * CAN_MAX_DLEN + 1] = {0};
    unsigned j = 0;
    json_t *trace = json_array();

    for (i = start; i < snap->frames; i++) {
        entry = &snap->trace[i % TRACE_SIZE];
        frame = &entry->frame;
        bytes[0] = '\0';
        for (j = 0; j < frame->len && j < CAN_MAX_DLEN; j++) {
            snprintf(bytes + 2 * j, 3, "%02x", frame->data[j]);
        }
        json_array_append_new(trace, json_pack("{s:I,s:I,s:i,s:s}",
                              "observed_ms", (json_int_t)entry->observedMs,
                              "can_id", (json_int_t)frame->can_id,
                              "dlc", frame->len, "data", bytes));
    }
    return trace;
}

static json_t *diagnostics(const BatterySnapshot *snap, Notifications *client) {

    const char *const groups[] = {"351", "355", "356", "359", "35C", "35E"};
    json_t *obj = NULL;
    json_t *ages = json_object();
    json_t *item = NULL;
    int i = 0;

    for (i = 0; i < GROUP_COUNT; i++) {
        item = json_object();
        add_age(item, snap, i);
        json_object_set_new(ages, groups[i], item);
    }

    obj = json_pack("{s:I,s:I,s:I,s:I,s:I,s:I,s:I,s:I,s:I,"
                    "s:i,s:b,s:I,s:I,s:o,s:o}",
                    "frames", (json_int_t)snap->frames,
                    "accepted", (json_int_t)snap->accepted,
                    "invalid", (json_int_t)snap->invalid,
                    "unsupported", (json_int_t)snap->unsupported,
                    "ignored", (json_int_t)snap->ignored,
                    "delayed", (json_int_t)snap->delayed,
                    "can_errors", (json_int_t)snap->canErrors,
                    "bus_offs", (json_int_t)snap->busOffs,
                    "last_can_error", (json_int_t)snap->lastCanError,
                    "link_errno", snap->linkError,
                    "notifications_enabled", client->enabled,
                    "notifications_dropped",
                    (json_int_t)atomic_load(&client->dropped),
                    "notifications_failed",
                    (json_int_t)atomic_load(&client->failed),
                    "groups", ages,
                    "recent_frames", recent_frames(snap));
    return obj;
}

json_t *json_serialize_battery(Resource resource, const BatterySnapshot *snap,
                               const Config *config, Notifications *client) {

    json_t *obj = sample_info(snap, config);

    if (!obj) {
        return NULL;
    }

    if (resource == RESOURCE_STATUS || resource == RESOURCE_SNAPSHOT ||
        resource == RESOURCE_METRICS || resource == RESOURCE_LIMITS) {
        add_readings(obj, snap, resource);
    }
    if (resource == RESOURCE_STATUS || resource == RESOURCE_SNAPSHOT ||
        resource == RESOURCE_ALARMS) {
        add_alarms(obj, snap);
    }
    if (resource == RESOURCE_STATUS || resource == RESOURCE_SNAPSHOT ||
        resource == RESOURCE_LIMITS) {
        json_object_set_new(obj, "charge_authorized", json_false());
        json_object_set_new(obj, "discharge_authorized", json_false());
        json_object_set_new(obj, "charge_reason",
                            json_string(limits_reason(snap, true)));
        json_object_set_new(obj, "discharge_reason",
                            json_string(limits_reason(snap, false)));
    }
    if (resource == RESOURCE_DIAGNOSTICS) {
        json_object_set_new(obj, "diagnostics", diagnostics(snap, client));
    }
    return obj;
}
