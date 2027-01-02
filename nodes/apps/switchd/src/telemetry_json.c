/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "jserdes.h"
#include "json_types.h"
#include "policy.h"
#include "snapshot.h"
#include "utils.h"

/* All serializers operate on one frozen view. Each field has the same
 * source, availability and unit across the legacy and snapshot routes. */
typedef enum {
    LEGACY,
    METRIC,
    SNAPSHOT
} OutputFormat;

typedef enum {
    READING,
    COUNT,
    FLAG,
    LINK_STATE,
    POE_STATE
} ValueKind;

typedef struct {
    uint32_t bit;
    const char *key;
    const char *metric;
    const char *unit;
    const char *scope;
    ValueKind kind;
    union {
        double reading;
        uint64_t count;
        bool flag;
    };
} Field;

static void sanitize_metric_token(char *token) {

    size_t i = 0;

    if (!token) {
        return;
    }

    for (i = 0; token[i] != '\0'; i++) {
        if (token[i] >= 'A' && token[i] <= 'Z') {
            token[i] = (char)(token[i] - 'A' + 'a');
        } else if ((token[i] >= 'a' && token[i] <= 'z') ||
                   (token[i] >= '0' && token[i] <= '9') ||
                   token[i] == '_') {
            continue;
        } else {
            token[i] = '_';
        }
    }
}

static void metric_name_for_port(char *buf,
                                 size_t len,
                                 const SwitchPortState *port,
                                 const char *suffix) {

    char role[SWITCHD_NAME_LEN] = {0};
    int ret = 0;

    if (!buf || len == 0 || !port || !suffix) {
        return;
    }

    buf[0] = '\0';

    if ((port->quality.valid & SWITCH_PORT_NAME) && port->name[0]) {
        snprintf(role, sizeof(role), "%s", port->name);
    } else {
        snprintf(role, sizeof(role), "port%u", port->id);
    }

    sanitize_metric_token(role);

    ret = snprintf(buf,
                   len,
                   "port_%u_%s_%s",
                   port->id,
                   role,
                   suffix);
    if (ret < 0 || ret >= (int)len) {
        buf[0] = '\0';
    }
}

static JsonObj *counter_json(uint64_t value) {

    char text[32] = {0};

    if (value <= INT64_MAX) {
        return json_integer((json_int_t)value);
    }

    /* Jansson integers are signed. Preserve all bits of Counter64. */
    snprintf(text, sizeof(text), "%" PRIu64, value);
    return json_string(text);
}

static JsonObj *field_value(const Field *field, OutputFormat format) {

    switch (field->kind) {
    case READING:
        return json_real(field->reading);
    case COUNT:
        if (format == METRIC) {
            return json_real((double)field->count);
        }
        return counter_json(field->count);
    case LINK_STATE:
        if (format == LEGACY) {
            return json_string(field->flag ? "up" : "down");
        }
        break;
    case POE_STATE:
        if (format == LEGACY) {
            return json_string(field->flag ? "on" : "off");
        }
        break;
    case FLAG:
        break;
    }

    if (format == METRIC) {
        return json_real(field->flag ? 1.0 : 0.0);
    }
    return json_boolean(field->flag);
}

static void add_time(JsonObj *json, uint64_t observedMs,
                     uint64_t ageMs, uint64_t maxAgeMs) {

    json_object_set_new(json, JSON_KEY_OBSERVED_MS,
                        observedMs ? json_integer(observedMs) : json_null());
    json_object_set_new(json, JSON_KEY_AGE_MS,
                        ageMs == UINT64_MAX ? json_null() :
                                              json_integer(ageMs));
    json_object_set_new(json, JSON_KEY_MAX_AGE_MS, json_integer(maxAgeMs));
}

static void add_field(JsonObj *out, OutputFormat format, const Field *field,
                      SwitchSignal signal, const SwitchPortState *port) {

    JsonObj *entry = NULL;
    JsonObj *value = NULL;
    char name[128] = {0};
    const char *metric = field->metric;
    bool valid = strcmp(signal.quality, "valid") == 0;

    if (valid && field->kind == READING && !isfinite(field->reading)) {
        signal.quality = "invalid";
        valid = false;
    }

    if (format == METRIC && !valid) {
        return;
    }

    value = valid ? field_value(field, format) : json_null();
    if (!value) {
        return;
    }

    if (format == LEGACY) {
        json_object_set_new(out, field->key, value);
        return;
    }

    entry = json_object();
    json_object_set_new(entry, JSON_KEY_VALUE, value);
    json_object_set_new(entry, JSON_KEY_UNIT, json_string(field->unit));
    json_object_set_new(entry, JSON_KEY_QUALITY, json_string(signal.quality));
    add_time(entry, signal.observedMs, signal.ageMs, signal.maxAgeMs);

    if (format == METRIC) {
        if (port) {
            metric_name_for_port(name, sizeof(name), port, field->metric);
            metric = name;
        }
        json_object_set_new(entry, JSON_KEY_NAME, json_string(metric));
        json_array_append_new(out, entry);
    } else {
        json_object_set_new(entry, JSON_KEY_SCOPE, json_string(field->scope));
        json_object_set_new(entry, JTAG_SOURCE, json_string("snmp"));
        json_object_set_new(out, field->key, entry);
    }
}

static void add_kpis(JsonObj *out, const SwitchdContext *ctx,
                     OutputFormat format, uint32_t mask) {

    const SwitchKpis *kpis = &ctx->kpis;
    const Field fields[] = {
        {SWITCH_KPI_POE_TOTAL, "poeTotalPowerWatts",
         JSON_METRIC_POE_TOTAL_POWER_WATTS, JSON_UNIT_W, "poe_output",
         READING, .reading = kpis->poeTotalPowerWatts},
        {SWITCH_KPI_POE_BUDGET, "poeMaxPowerWatts",
         JSON_METRIC_POE_MAX_POWER_WATTS, JSON_UNIT_W, "poe_budget",
         READING, .reading = kpis->poeMaxPowerWatts},
        {SWITCH_KPI_SYSTEM_TEMP, "systemTemperatureC",
         JSON_METRIC_SYSTEM_TEMPERATURE_C, JSON_UNIT_C, "switch_system",
         READING, .reading = kpis->systemTemperatureC},
        {SWITCH_KPI_AMBIENT_TEMP, "ambientTemperatureC",
         JSON_METRIC_AMBIENT_TEMPERATURE_C, JSON_UNIT_C, "ambient",
         READING, .reading = kpis->ambientTemperatureC},
        {SWITCH_KPI_SYSTEM_POWER, "systemPowerWatts",
         JSON_METRIC_SYSTEM_POWER_WATTS, JSON_UNIT_W, "switch_system",
         READING, .reading = kpis->systemPowerWatts},
        {SWITCH_KPI_INPUT_VOLTAGE, "inputVoltage",
         JSON_METRIC_INPUT_VOLTAGE, JSON_UNIT_V, "switch_input",
         READING, .reading = kpis->inputVoltage},
        {SWITCH_KPI_SYSTEM_CURRENT, "systemCurrentAmps",
         JSON_METRIC_SYSTEM_CURRENT_AMPS, JSON_UNIT_A, "switch_system",
         READING, .reading = kpis->systemCurrentAmps},
        {SWITCH_KPI_LINK_ALARM, "inputLinkFailureAlarm",
         JSON_METRIC_INPUT_LINK_FAILURE_ALARM, JSON_UNIT_BOOL, "switch_alarm",
         FLAG, .flag = kpis->inputLinkFailureAlarm},
        {SWITCH_KPI_POE_ALARM, "inputPoeFailureAlarm",
         JSON_METRIC_INPUT_POE_FAILURE_ALARM, JSON_UNIT_BOOL, "switch_alarm",
         FLAG, .flag = kpis->inputPoeFailureAlarm}
    };
    size_t i = 0;

    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        if (mask & fields[i].bit) {
            add_field(out, format, &fields[i],
                      snapshot_kpi(ctx, fields[i].bit), NULL);
        }
    }
}

static void add_port(JsonObj *out, const SwitchdContext *ctx,
                     const SwitchPortState *port, OutputFormat format) {

    const Field fields[] = {
        {0, "present", "present", JSON_UNIT_BOOL, "interface",
         FLAG, .flag = port->present},
        {SWITCH_PORT_ADMIN, "adminState", "admin_up", JSON_UNIT_BOOL,
         "interface", LINK_STATE, .flag = port->adminUp},
        {SWITCH_PORT_LINK, "linkState", "link_up", JSON_UNIT_BOOL,
         "interface", LINK_STATE, .flag = port->linkUp},
        {SWITCH_PORT_SPEED, "speedBps", "speed_bps", "bps",
         "interface", COUNT, .count = port->speedBps},
        {SWITCH_PORT_RX_BYTES, "rxBytes", "rx_bytes", "bytes",
         "interface", COUNT, .count = port->rxBytes},
        {SWITCH_PORT_TX_BYTES, "txBytes", "tx_bytes", "bytes",
         "interface", COUNT, .count = port->txBytes},
        {SWITCH_PORT_RX_PACKETS, "rxPackets", "rx_packets", "packets",
         "interface", COUNT, .count = port->rxPackets},
        {SWITCH_PORT_TX_PACKETS, "txPackets", "tx_packets", "packets",
         "interface", COUNT, .count = port->txPackets},
        {SWITCH_PORT_RX_ERRORS, "rxErrors", "rx_errors", "count",
         "interface", COUNT, .count = port->rxErrors},
        {SWITCH_PORT_TX_ERRORS, "txErrors", "tx_errors", "count",
         "interface", COUNT, .count = port->txErrors},
        {SWITCH_PORT_RX_DROPS, "rxDrops", "rx_drops", "count",
         "interface", COUNT, .count = port->rxDrops},
        {SWITCH_PORT_TX_DROPS, "txDrops", "tx_drops", "count",
         "interface", COUNT, .count = port->txDrops},
        {SWITCH_PORT_POE_SUPPORT, "poeSupported", "poe_supported",
         JSON_UNIT_BOOL, "port_poe", FLAG, .flag = port->poeSupported},
        {SWITCH_PORT_POE_ADMIN, "poeState", "poe_enabled",
         JSON_UNIT_BOOL, "port_poe", POE_STATE, .flag = port->poeEnabled},
        {SWITCH_PORT_POE_OPER, "poeOperational", "poe_operational",
         JSON_UNIT_BOOL, "port_poe", FLAG, .flag = port->poeOperational},
        {SWITCH_PORT_POE_CLASS, "poeClass", "poe_class",
         "class", "port_poe", COUNT, .count = port->poeClass},
        {SWITCH_PORT_POWER, "powerWatts", "poe_power_watts",
         JSON_UNIT_W, "port_poe_output", READING, .reading = port->powerWatts},
        {SWITCH_PORT_VOLTAGE, "voltage", "poe_voltage",
         JSON_UNIT_V, "port_poe_output", READING, .reading = port->voltage},
        {SWITCH_PORT_CURRENT, "currentAmps", "poe_current_amps",
         JSON_UNIT_A, "port_poe_output", READING, .reading = port->currentAmps}
    };
    SwitchSignal signal = {0};
    size_t i = 0;
    bool valid = false;

    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        if (ctx) {
            signal = snapshot_port(ctx, port, fields[i].bit);
        } else {
            /* The direct legacy helper accepts a prefiltered row. */
            valid = fields[i].bit ? (port->quality.valid & fields[i].bit) != 0
                                  : port->present;
            signal.quality = valid ? "valid" : "unknown";
        }
        add_field(out, format, &fields[i], signal, port);
    }
}

static JsonObj *text_or_null(bool valid, const char *text) {

    return valid && text[0] ? json_string(text) : json_null();
}

static JsonObj *identity_json(const SwitchdContext *ctx) {

    const SwitchInfo *info = &ctx->info;
    bool fresh = ctx->snapshot.info.fresh;
    JsonObj *json = json_object();

    json_object_set_new(json, "vendor", text_or_null(fresh, info->vendor));
    json_object_set_new(json, JTAG_MODEL, text_or_null(fresh, info->model));
    json_object_set_new(json, "expectedModel",
                        text_or_null(true, info->expectedModel));
    json_object_set_new(json, "serial", text_or_null(fresh, info->serial));
    json_object_set_new(json, "hardwareVersion",
                        text_or_null(fresh, info->hardwareVersion));
    json_object_set_new(json, JTAG_SOFTWARE_VERSION,
                        text_or_null(fresh, info->softwareVersion));
    json_object_set_new(json, "managementAddress",
                        text_or_null(fresh, info->managementAddress));
    json_object_set_new(json, JTAG_PORT_COUNT,
                        fresh ? json_integer(info->portCount) : json_null());
    return json;
}

JsonObj *json_serialize_switch_info(const SwitchdContext *ctx) {

    JsonObj *json = identity_json(ctx);

    json_object_set_new(json, JTAG_REACHABLE,
                        json_boolean(ctx->info.reachable));
    json_object_set_new(json, "updatedAt", json_integer(ctx->info.updatedAt));
    return json;
}

JsonObj *json_serialize_switch_health(const SwitchdContext *ctx) {

    JsonObj *json = json_object();
    uint32_t mask = SWITCH_KPI_POE_TOTAL | SWITCH_KPI_POE_BUDGET |
                    SWITCH_KPI_SYSTEM_TEMP | SWITCH_KPI_AMBIENT_TEMP |
                    SWITCH_KPI_SYSTEM_POWER;

    json_object_set_new(json, JTAG_REACHABLE,
                        json_boolean(ctx->info.reachable));
    json_object_set_new(json, JTAG_STATE,
                        json_string(state_to_str(ctx->state)));
    json_object_set_new(json, "pollFailures",
                        json_integer(ctx->info.pollFailures));
    add_kpis(json, ctx, LEGACY, mask);
    return json;
}

JsonObj *json_serialize_switch_kpis(const SwitchdContext *ctx) {

    JsonObj *json = json_object();

    add_kpis(json, ctx, LEGACY, UINT32_MAX);
    json_object_set_new(json, "updatedAt", json_integer(ctx->kpis.updatedAt));
    return json;
}

static JsonObj *port_json(const SwitchdContext *ctx,
                          const SwitchPortState *port, OutputFormat format) {

    JsonObj *json = NULL;
    bool fresh = false;

    if (!port) {
        return NULL;
    }

    fresh = !ctx || ctx->snapshot.ports.fresh;
    json = json_object();
    json_object_set_new(json, JTAG_ID, json_integer(port->id));
    json_object_set_new(json, JTAG_NAME,
                        text_or_null(port->quality.valid & SWITCH_PORT_NAME,
                                     port->name));
    json_object_set_new(json, "media", text_or_null(fresh, port->media));
    add_port(json, ctx, port, format);

    if (format == LEGACY) {
        json_object_set_new(json, "fault",
                            fresh ? json_string(port->fault) : json_null());
        json_object_set_new(json, "updatedAt", json_integer(port->updatedAt));
    }
    return json;
}

JsonObj *json_serialize_port(const SwitchPortState *port) {

    return port_json(NULL, port, LEGACY);
}

JsonObj *json_serialize_port_with_policy(const SwitchdContext *ctx,
                                         const SwitchPortState *port) {

    JsonObj *json = port_json(ctx, port, LEGACY);

    if (json && ctx) {
        json_object_set_new(json, "policy",
                            policy_serialize_overlay(ctx, port->id));
    }
    return json;
}

JsonObj *json_serialize_ports(const SwitchdContext *ctx) {

    JsonObj *ports = json_array();
    uint32_t i = 0;

    for (i = 0; ctx && i < ctx->portCount && i < SWITCHD_MAX_PORTS; i++) {
        json_array_append_new(ports,
                              json_serialize_port_with_policy(ctx,
                                                              &ctx->ports[i]));
    }
    return ports;
}

JsonObj *json_serialize_metrics(const SwitchdContext *ctx) {

    JsonObj *json = NULL;
    JsonObj *metrics = NULL;
    uint32_t i = 0;

    if (!ctx) {
        return NULL;
    }

    json = json_object();
    metrics = json_array();
    add_kpis(metrics, ctx, METRIC, UINT32_MAX);
    for (i = 0; i < ctx->portCount && i < SWITCHD_MAX_PORTS; i++) {
        if (ctx->ports[i].id) {
            add_port(metrics, ctx, &ctx->ports[i], METRIC);
        }
    }

    /* A port-only refresh must never advance the switch KPI timestamp. */
    json_object_set_new(json, JSON_KEY_TIMESTAMP_MS,
                        json_integer(ctx->snapshot.kpis.observedMs));
    json_object_set_new(json, JSON_KEY_METRICS, metrics);
    return json;
}

static JsonObj *group_json(const SwitchPollGroup *group) {

    JsonObj *json = json_object();

    json_object_set_new(json, JSON_KEY_ATTEMPTED_MS,
                        group->attemptedMs ? json_integer(group->attemptedMs) :
                                             json_null());
    add_time(json, group->observedMs, group->ageMs, group->maxAgeMs);
    json_object_set_new(json, JTAG_RESULT, json_integer(group->result));
    json_object_set_new(json, "fresh", json_boolean(group->fresh));
    return json;
}

JsonObj *json_serialize_snapshot(const SwitchdContext *ctx) {

    JsonObj *json = NULL;
    JsonObj *transport = NULL;
    JsonObj *kpis = NULL;
    JsonObj *ports = NULL;
    uint32_t i = 0;

    if (!ctx) {
        return NULL;
    }

    json = json_object();
    transport = json_object();
    kpis = json_object();
    ports = json_array();

    json_object_set_new(json, "schema_version", json_integer(1));
    json_object_set_new(json, "boot_id", json_string(ctx->snapshot.bootId));
    json_object_set_new(json, "instance_id",
                        json_string(ctx->snapshot.instanceId));
    json_object_set_new(json, "seq", counter_json(ctx->snapshot.seq));

    json_object_set_new(transport, JTAG_REACHABLE,
                        json_boolean(ctx->info.reachable));
    json_object_set_new(transport, JTAG_STATE,
                        json_string(state_to_str(ctx->state)));
    json_object_set_new(transport, "info", group_json(&ctx->snapshot.info));
    json_object_set_new(transport, "kpis", group_json(&ctx->snapshot.kpis));
    json_object_set_new(transport, JTAG_PORTS,
                        group_json(&ctx->snapshot.ports));
    json_object_set_new(json, "transport", transport);
    json_object_set_new(json, "identity", identity_json(ctx));

    add_kpis(kpis, ctx, SNAPSHOT, UINT32_MAX);
    json_object_set_new(json, "kpis", kpis);
    for (i = 0; i < ctx->portCount && i < SWITCHD_MAX_PORTS; i++) {
        json_array_append_new(ports, port_json(ctx, &ctx->ports[i], SNAPSHOT));
    }
    json_object_set_new(json, JTAG_PORTS, ports);
    return json;
}
