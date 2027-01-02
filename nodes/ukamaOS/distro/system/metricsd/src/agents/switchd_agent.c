/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdbool.h>

#include <curl/curl.h>
#include <jansson.h>

#include "agents.h"
#include "power_metrics.h"

#include "usys_log.h"
#include "usys_services.h"

#ifndef RETURN_OK
#define RETURN_OK 0
#endif

#ifndef RETURN_NOTOK
#define RETURN_NOTOK -1
#endif

static const PowerField switchFields[] = {
    {"poe_total_power_watts",   "W"},
    {"poe_max_power_watts",     "W"},
    {"system_temperature_c",    "C"},
    {"ambient_temperature_c",   "C"},
    {"system_power_watts",      "W"},
    {"input_voltage",           "V"},
    {"system_current_amps",     "A"},
    {"input_link_failure_alarm", "bool"},
    {"input_poe_failure_alarm",  "bool"}
};

static const PowerField portFields[] = {
    {"_present",           "bool"},
    {"_admin_up",          "bool"},
    {"_link_up",           "bool"},
    {"_speed_bps",         "bps"},
    {"_rx_bytes",          "bytes"},
    {"_tx_bytes",          "bytes"},
    {"_rx_packets",        "packets"},
    {"_tx_packets",        "packets"},
    {"_rx_errors",         "count"},
    {"_tx_errors",         "count"},
    {"_rx_drops",          "count"},
    {"_tx_drops",          "count"},
    {"_poe_supported",     "bool"},
    {"_poe_enabled",       "bool"},
    {"_poe_operational",   "bool"},
    {"_poe_class",         "class"},
    {"_poe_power_watts",   "W"},
    {"_poe_voltage",       "V"},
    {"_poe_current_amps",  "A"}
};

static bool ends_with(const char *name, const char *suffix) {

    size_t len = strlen(name);
    size_t size = strlen(suffix);

    return len >= size && !strcasecmp(name + len - size, suffix);
}

static bool port_key(const char *key) {

    /* Reserve the companion suffixes to avoid registry collisions. */
    return !strncmp(key, "port_", 5) && key[5] &&
           !ends_with(key, "_valid") && !ends_with(key, "_age_ms");
}

static const char *expected_unit(const char *key, const char *declared) {

    size_t i = 0;

    for (i = 0; i < sizeof(switchFields) / sizeof(switchFields[0]); i++) {
        if (!strcmp(key, switchFields[i].name)) {
            return switchFields[i].unit;
        }
    }
    if (port_key(key)) {
        for (i = 0; i < sizeof(portFields) / sizeof(portFields[0]); i++) {
            if (ends_with(key, portFields[i].name)) {
                return portFields[i].unit;
            }
        }
    }

    /* Keep extensible port metrics. Pin a new unit on first valid use. */
    if (declared && *declared) {
        return declared;
    }
    return NULL;
}

const PowerSource switchdMetrics = {
    .unit = expected_unit,
    .dynamicKey = port_key,
    .dynamicHelp = "Switch metric",
    .allowFullName = true
};

typedef struct {
    char    *data;
    size_t   len;
} HttpBuf;

/* Bound the in-memory body while allowing a full 32-port response. */
#define SWITCH_MAX_RESPONSE (2U * 1024U * 1024U)

static size_t curl_write_cb(void *contents, size_t size, size_t count,
                            void *userData) {

    HttpBuf *buf = userData;
    size_t total = 0;
    char *data = NULL;

    if (!size || count > (SWITCH_MAX_RESPONSE - buf->len) / size) {
        return 0;
    }

    total = size * count;
    data = realloc(buf->data, buf->len + total + 1);
    if (!data) {
        return 0;
    }

    buf->data = data;
    memcpy(buf->data + buf->len, contents, total);
    buf->len += total;
    buf->data[buf->len] = '\0';

    return total;
}

static int http_get_json(const char *url, json_t **outRoot) {

    int ret = RETURN_NOTOK;
    CURL *curl = NULL;
    CURLcode cres = CURLE_OK;
    HttpBuf buf = {0};
    json_error_t jerr = {0};
    long status = 0;

    if (!url || !outRoot) {
        return RETURN_NOTOK;
    }

    *outRoot = NULL;

    curl = curl_easy_init();
    if (!curl) {
        usys_log_error("switchd_agent: curl_easy_init failed");
        return RETURN_NOTOK;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 1500L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 700L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    cres = curl_easy_perform(curl);
    if (cres != CURLE_OK) {
        usys_log_error("switchd_agent: curl failed url=%s err=%s",
                       url, curl_easy_strerror(cres));
        goto done;
    }

    if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK ||
        status != 200 || !buf.len) {
        usys_log_error("switchd_agent: no usable response url=%s http=%ld",
                       url, status);
        goto done;
    }

    *outRoot = json_loadb(buf.data, buf.len, JSON_REJECT_DUPLICATES, &jerr);
    if (!*outRoot) {
        usys_log_error("switchd_agent: json parse failed url=%s line=%d: %s",
                       url, jerr.line, jerr.text);
        goto done;
    }

    ret = RETURN_OK;

done:
    curl_easy_cleanup(curl);
    free(buf.data);

    return ret;
}

int switchd_collect_stat(MetricsCatConfig *cfgStat, metricAddFunc addFunc) {

    int port = 0;
    int len = 0;
    int ret = RETURN_NOTOK;
    int64_t startedMs = -1;
    char urlBuf[256] = {0};
    const char *path = "/v1/metrics";
    json_t *root = NULL;

    if (!cfgStat || !addFunc) {
        return RETURN_NOTOK;
    }
    if (cfgStat->url && cfgStat->url[0]) {
        path = cfgStat->url;
    }

    port = usys_find_service_port(SERVICE_SWITCH);
    if (port <= 0 || port > 65535 || path[0] != '/') {
        usys_log_error("switchd_agent: invalid service port or path for %s",
                       SERVICE_SWITCH);
    } else {
        len = snprintf(urlBuf, sizeof(urlBuf), "http://127.0.0.1:%d%s",
                       port, path);
        if (len > 0 && (size_t)len < sizeof(urlBuf)) {
            startedMs = power_metrics_now_ms();
            (void)http_get_json(urlBuf, &root);
        }
    }

    /* Keep the full objects until both configured and dynamic port KPIs
     * have consumed their timestamps, units and quality. A NULL body
     * invalidates both groups on the same collection attempt. */
    ret = power_metrics_update(cfgStat, &switchdMetrics, addFunc, root,
                               startedMs);
    if (ret != RETURN_OK) {
        usys_log_error("switchd_agent: switch metrics unavailable");
    }
    json_decref(root);
    return ret;
}
