/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>
#include <jansson.h>

#include "agents.h"
#include "power_metrics.h"
#include "usys_log.h"

static const PowerField batteryFields[] = {
    {"battery_voltage",           "V"},
    {"battery_current",           "A"},
    {"battery_power",             "W"},
    {"battery_temperature",       "C"},
    {"battery_soc",               "%"},
    {"battery_soh",               "%"},
    {"module_count",              "count"},
    {"protection_mask",           "mask"},
    {"warning_mask",              "mask"},
    {"charge_voltage_limit",      "V"},
    {"charge_current_limit",      "A"},
    {"discharge_current_limit",   "A"},
    {"charge_enabled",            "bool"},
    {"discharge_enabled",         "bool"},
    {"force_charge_i",            "bool"},
    {"force_charge_ii",           "bool"},
    {"full_charge_requested",     "bool"}
};

static const char *battery_unit(const char *key, const char *declared) {

    size_t count = sizeof(batteryFields) / sizeof(batteryFields[0]);
    size_t i = 0;

    (void)declared;
    for (i = 0; i < count; i++) {
        if (!strcmp(key, batteryFields[i].name)) {
            return batteryFields[i].unit;
        }
    }
    return NULL;
}

const PowerSource batteryMetrics = {
    .unit = battery_unit,
    .requireCommOk = true
};

/* Use the same explicit bench override and service key as battery.d. */
static int battery_port(void) {

    const char *text = getenv("BATTERY_PORT");
    long port = 0;

    if (!text) {
        return usys_find_service_port("battery");
    }
    if (!*text || strspn(text, "0123456789") != strlen(text)) {
        return 0;
    }
    port = strtol(text, NULL, 10);
    return port > 0 && port <= 65535 ? (int)port : 0;
}

typedef struct {
    char data[16384];
    size_t len;
} HttpBuf;

static size_t append_response(void *contents, size_t size, size_t count,
                              void *userData) {

    HttpBuf *buf = userData;
    size_t total = 0;

    if (!size || count > (sizeof(buf->data) - buf->len) / size) {
        return 0;
    }
    total = size * count;
    memcpy(buf->data + buf->len, contents, total);
    buf->len += total;
    return total;
}

static json_t *read_metrics(const char *path) {

    int port = battery_port();
    char url[256] = {0};
    int len = 0;
    HttpBuf buf = {0};
    CURL *curl = NULL;
    long status = 0;
    json_t *root = NULL;

    if (port <= 0 || port > 65535 || !path || path[0] != '/') {
        return NULL;
    }
    len = snprintf(url, sizeof(url), "http://127.0.0.1:%d%s", port, path);
    if (len <= 0 || (size_t)len >= sizeof(url)) {
        return NULL;
    }
    curl = curl_easy_init();
    if (!curl) {
        return NULL;
    }

    if (!curl_easy_setopt(curl, CURLOPT_URL, url) &&
        !curl_easy_setopt(curl, CURLOPT_NOPROXY, "*") &&
        !curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_response) &&
        !curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf) &&
        !curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 1000L) &&
        !curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 500L) &&
        !curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) &&
        curl_easy_perform(curl) == CURLE_OK &&
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK &&
        status == 200 && buf.len) {
        root = json_loadb(buf.data, buf.len, JSON_REJECT_DUPLICATES, NULL);
    }
    curl_easy_cleanup(curl);

    /* A partial snapshot can still contain a valid SOC after limits expire. */
    if (json_integer_value(json_object_get(root, "schema_version")) != 1 ||
        !json_is_false(json_object_get(root, "profile_mismatch"))) {
        json_decref(root);
        return NULL;
    }
    return root;
}

int battery_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc) {

    const char *path = "/v1/metrics";
    json_t *root = NULL;
    int64_t startedMs = 0;
    int result = RETURN_NOTOK;

    if (!stat || !addFunc) {
        return RETURN_NOTOK;
    }
    if (stat->url && *stat->url) {
        path = stat->url;
    }

    startedMs = power_metrics_now_ms();
    root = read_metrics(path);
    result = power_metrics_update(stat, &batteryMetrics, addFunc, root,
                                  startedMs);
    if (result != RETURN_OK) {
        usys_log_debug("battery_agent: battery metrics unavailable");
    }
    json_decref(root);
    return result;
}
