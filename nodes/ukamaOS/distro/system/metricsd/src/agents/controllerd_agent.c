/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <string.h>

#include <curl/curl.h>
#include <jansson.h>

#include "agents.h"
#include "power_metrics.h"

#include "usys_log.h"
#include "usys_services.h"

static const PowerField controllerFields[] = {
    {"solar_panel_voltage",       "V"},
    {"solar_panel_current",       "A"},
    {"solar_panel_power",         "W"},
    {"solar_yield_today",         "kWh"},
    {"solar_yield_total",         "kWh"},
    {"battery_voltage",           "V"},
    {"mppt_output_current_a",     "A"},
    {"mppt_efficiency",           "%"},
    {"battery_charge_percentage", "%"},
    {"controller_temperature",    "C"},
    {"load_current",              "A"}
};

static const char *controller_unit(const char *key, const char *declared) {

    size_t i = 0;
    size_t count = sizeof(controllerFields) / sizeof(controllerFields[0]);

    (void)declared;

    for (i = 0; i < count; i++) {
        if (!strcmp(key, controllerFields[i].name)) {
            return controllerFields[i].unit;
        }
    }
    return NULL;
}

const PowerSource controllerdMetrics = {
    .unit = controller_unit,
    .requireCommOk = true
};

/* Bound the response for the eleven configured controller measurements. */
typedef struct {
    char data[16384];
    size_t len;
} HttpBuf;

static size_t curl_write_cb(void *contents, size_t size, size_t count,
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

static json_t *read_metrics(const char *url) {

    CURL *curl = curl_easy_init();
    CURLcode result = CURLE_OK;
    HttpBuf buf = {0};
    json_error_t error = {0};
    json_t *root = NULL;
    long status = 0;

    if (!curl) {
        return NULL;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 1500L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 700L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    result = curl_easy_perform(curl);
    if (result != CURLE_OK) {
        usys_log_error("controllerd_agent: %s", curl_easy_strerror(result));
    } else if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status)
               != CURLE_OK || status != 200 || !buf.len) {
        usys_log_error("controllerd_agent: no data, HTTP %ld", status);
    } else {
        root = json_loadb(buf.data, buf.len, JSON_REJECT_DUPLICATES, &error);
        if (!root) {
            usys_log_error("controllerd_agent: invalid JSON: %s", error.text);
        }
    }

    curl_easy_cleanup(curl);
    return root;
}

int controllerd_collect_stat(MetricsCatConfig *cfgStat, metricAddFunc addFunc) {

    int port = 0;
    int len = 0;
    int ret = RETURN_NOTOK;
    int64_t startedMs = -1;
    const char *path = "/v1/metrics";
    char url[256] = {0};
    json_t *root = NULL;

    if (!cfgStat || !addFunc) {
        return RETURN_NOTOK;
    }

    if (cfgStat->url && cfgStat->url[0]) {
        path = cfgStat->url;
    }

    port = usys_find_service_port(SERVICE_CONTROLLER);
    if (port > 0 && port <= 65535 && path[0] == '/') {
        len = snprintf(url, sizeof(url), "http://127.0.0.1:%d%s", port, path);
        if (len > 0 && (size_t)len < sizeof(url)) {
            startedMs = power_metrics_now_ms();
            root = read_metrics(url);
        }
    }

    /* A failed request must hide all previously exported charger values. */
    ret = power_metrics_update(cfgStat, &controllerdMetrics, addFunc, root,
                               startedMs);
    if (ret != RETURN_OK) {
        usys_log_error("controllerd_agent: controller metrics unavailable");
    }

    json_decref(root);
    return ret;
}
