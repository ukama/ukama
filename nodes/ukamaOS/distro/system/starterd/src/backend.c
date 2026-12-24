/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "backend.h"

/* An incomplete configuration must never enable unauthenticated updates. */
bool backend_enabled(void) {

    const char *base = getenv("UKAMA_BACKEND_URL");

    return base && *base;
}

static size_t receive(char *ptr, size_t size, size_t count, void *arg) {

    BackendReply *reply = arg;
    size_t left = sizeof(reply->data) - reply->size - 1;
    size_t length = size * count;

    if (!size || count > left / size) {
        return 0;
    }
    memcpy(reply->data + reply->size, ptr, length);
    reply->size += length;
    reply->data[reply->size] = '\0';
    return length;
}

static size_t header(char *ptr, size_t size, size_t count, void *arg) {

    static const char key[] = "X-Ukama-Signature:";
    BackendReply *reply = arg;
    size_t length = size * count;
    size_t start = sizeof(key) - 1;
    size_t end = length;

    if (length < start || strncasecmp(ptr, key, start)) {
        return length;
    }
    while (start < end && (ptr[start] == ' ' || ptr[start] == '\t')) {
        start++;
    }
    while (end > start && (ptr[end - 1] == '\n' || ptr[end - 1] == '\r')) {
        end--;
    }
    if (end - start != 128 || reply->signature[0]) {
        return 0;
    }
    memcpy(reply->signature, ptr + start, 128);
    return length;
}

static bool configure(CURL *curl, const char *url, BackendReply *reply) {

    const char *ca = getenv("UKAMA_BACKEND_CA");
    const char *cert = getenv("UKAMA_BACKEND_CERT");
    const char *key = getenv("UKAMA_BACKEND_KEY");

    if (!ca || !*ca || !cert || !*cert || !key || !*key) {
        return false;
    }
    return !curl_easy_setopt(curl, CURLOPT_URL, url) &&
           !curl_easy_setopt(curl, CURLOPT_CAINFO, ca) &&
           !curl_easy_setopt(curl, CURLOPT_SSLCERT, cert) &&
           !curl_easy_setopt(curl, CURLOPT_SSLKEY, key) &&
           !curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) &&
           !curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) &&
           !curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) &&
           !curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) &&
           !curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L) &&
           !curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L) &&
           !curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header) &&
           !curl_easy_setopt(curl, CURLOPT_HEADERDATA, reply) &&
           !curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive) &&
           !curl_easy_setopt(curl, CURLOPT_WRITEDATA, reply);
}

int backend_call(const char *path, json_t *body, BackendReply *reply) {

    const char *base = getenv("UKAMA_BACKEND_URL");
    char url[2048] = {0};
    char *payload = NULL;
    struct curl_slist *headers = NULL;
    CURL *curl = NULL;
    long status = 0;
    int n = 0;

    memset(reply, 0, sizeof(*reply));
    if (!base || strncmp(base, "https://", 8) || !base[8] ||
        strpbrk(base, "?#@ \r\n\t") || base[strlen(base) - 1] == '/') {
        return 0;
    }
    n = snprintf(url, sizeof(url), "%s%s", base, path);
    if (n <= 0 || (size_t)n >= sizeof(url)) {
        return 0;
    }
    curl = curl_easy_init();
    if (!curl || !configure(curl, url, reply)) {
        goto done;
    }
    if (body) {
        payload = json_dumps(body, JSON_COMPACT);
        headers = curl_slist_append(NULL, "Content-Type: application/json");
        if (!payload || !headers ||
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) ||
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload)) {
            goto done;
        }
    }
    if (curl_easy_perform(curl) == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    }

done:
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    free(payload);
    return (int)status;
}

/* A 200 alone cannot retire work. Require the exact committed receipt. */
bool backend_post(const char *path, json_t *body) {

    BackendReply reply = {0};
    json_t *ack = NULL;
    bool ok = false;

    if (!body || backend_call(path, body, &reply) != 200) {
        return false;
    }
    ack = json_loadb(reply.data, reply.size, JSON_REJECT_DUPLICATES, NULL);
    ok = ack && json_equal(ack, body);
    json_decref(ack);
    return ok;
}

bool backend_repair(json_t *receipt, const char *phase, const char *reason) {

    json_int_t id = 0;
    const char *board = NULL;
    const char *release = NULL;
    const char *sha = NULL;
    json_t *body = NULL;
    bool ok = false;

    if (json_unpack(receipt, "{s:I,s:s,s:s,s:s}", "repairId", &id,
                    "board", &board, "release", &release, "sha256", &sha)) {
        return false;
    }
    body = json_pack("{s:I,s:s,s:s,s:s,s:s,s:s}", "repairId", id,
                     "board", board, "release", release, "sha256", sha,
                     "phase", phase, "reason", reason ? reason : "");
    ok = backend_post("/v1/repairs/result", body);
    json_decref(body);
    return ok;
}
