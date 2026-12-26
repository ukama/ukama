/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <jansson.h>
#include <limits.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "healthd.h"

#define STATUS_LIMIT (256 * 1024)

typedef struct {
    char bytes[STATUS_LIMIT];
    size_t used;
} Response;

static size_t receive(char *data, size_t size, size_t items, void *context) {

    Response *response = context;
    size_t count = 0;

    if (!size || items > (STATUS_LIMIT - response->used) / size) {
        return 0;
    }
    count = items * size;
    memcpy(response->bytes + response->used, data, count);
    response->used += count;

    return count;
}

int probe_init(Health *health) {

    const char *port = getenv("STARTERD_HTTP_PORT");
    struct servent *service = NULL;
    unsigned long value = 0;

    if (health->rescue) {
        return 0;
    }

    if (port && *port) {
        if (strspn(port, "0123456789") != strlen(port)) {
            return -1;
        }
        value = strtoul(port, NULL, 10);
    } else {
        service = getservbyname("starter", "tcp");
        if (!service) {
            return -1;
        }
        value = ntohs(service->s_port);
    }

    if (!value || value > 65535) {
        return -1;
    }
    health->port = value;

    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? 0 : -1;
}

/* Fixed loopback destination. Do not follow redirects or proxy settings. */
static bool fetch(unsigned port, Response *response) {

    char url[64] = {0};
    CURL *curl = NULL;
    long code = 0;
    bool ok = false;

    snprintf(url, sizeof(url), "http://127.0.0.1:%u/v1/status", port);
    curl = curl_easy_init();
    if (!curl) {
        return false;
    }

    if (curl_easy_setopt(curl, CURLOPT_URL, url) ||
        curl_easy_setopt(curl, CURLOPT_PROXY, "") ||
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 800L) ||
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive) ||
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, response)) {
        goto done;
    }

    if (curl_easy_perform(curl) == CURLE_OK) {
        ok = curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code) == 0;
    }

done:
    curl_easy_cleanup(curl);
    return ok && code == 200;
}

static bool read_reason(json_t *value, Sample *sample) {

    const char *chars = "0123456789abcdefghijklmnopqrstuvwxyz"
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZ._:+-";
    const char *reason = json_string_value(value);
    size_t size = json_string_length(value);

    if (!reason || !size || size >= sizeof(sample->reason)) {
        return false;
    }
    if (strspn(reason, chars) != size || !strcmp(reason, "-")) {
        return false;
    }
    memcpy(sample->reason, reason, size + 1);
    return true;
}

static ProbeResult parse_status(json_t *meta, Sample *sample) {

    json_t *progress = json_object_get(meta, "supervisorProgress");
    json_t *ready = json_object_get(meta, "bootCompleted");
    json_t *request = json_object_get(meta, "recoveryRequired");
    json_t *repair = json_object_get(meta, "repairId");
    json_t *pid = json_object_get(meta, "pid");
    json_int_t number = json_integer_value(pid);

    if (!json_is_object(meta)) {
        return PROBE_INVALID;
    }
    if (!progress && !ready && !request && json_object_get(meta, "readiness")) {
        return PROBE_LEGACY;
    }
    if (!json_is_integer(progress) || json_integer_value(progress) < 0 ||
        !json_is_boolean(ready) || !json_is_boolean(request) ||
        number <= 0 || number > INT_MAX) {
        return PROBE_INVALID;
    }

    sample->pid = (pid_t)number;
    sample->progress = json_integer_value(progress);
    sample->ready = json_is_true(ready);
    sample->recovery = json_is_true(request);
    if (repair) {
        if (!json_is_integer(repair) || json_integer_value(repair) < 0) {
            return PROBE_INVALID;
        }
        sample->repair = json_integer_value(repair);
    }
    if (sample->recovery &&
        !read_reason(json_object_get(meta, "recoveryReason"), sample)) {
        return PROBE_INVALID;
    }
    return PROBE_OK;
}

/* B only needs its local work loop to touch a private file in tmpfs. */
static ProbeResult recovery_progress(Sample *sample) {

    struct stat st = {0};

    if (lstat(HEALTH_RECOVERY_HEARTBEAT, &st)) {
        return PROBE_DOWN;
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        st.st_nlink != 1 || (st.st_mode & 0022)) {
        return PROBE_INVALID;
    }

    sample->progress = (uint64_t)st.st_mtim.tv_sec * 1000000000ULL;
    sample->progress += st.st_mtim.tv_nsec;
    sample->ready = true;
    return PROBE_OK;
}

ProbeResult probe(Health *health, Sample *sample) {

    static Response response;
    ProbeResult result = PROBE_INVALID;
    json_t *root = NULL;

    *sample = (Sample){0};
    if (health->rescue) {
        return recovery_progress(sample);
    }

    response.used = 0;
    if (!fetch(health->port, &response)) {
        return PROBE_DOWN;
    }
    root = json_loadb(response.bytes, response.used,
                      JSON_REJECT_DUPLICATES, NULL);
    if (!root) {
        return PROBE_INVALID;
    }
    result = parse_status(json_object_get(root, "starterd"), sample);
    json_decref(root);

    if (result == PROBE_OK && !starter_peer(sample->pid, health->port)) {
        return PROBE_INVALID;
    }
    return result;
}
