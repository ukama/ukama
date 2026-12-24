/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend.h"
#include "usys_services.h"

typedef struct {
    char data[8192];
    size_t size;
} Reply;

/* Never follow redirects or inherit a proxy for local Mesh or downloads. */
static bool configure(CURL *curl, const char *url) {

#if LIBCURL_VERSION_NUM >= 0x075500
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http")) {
#else
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP)) {
#endif
        return false;
    }
    return !curl_easy_setopt(curl, CURLOPT_URL, url) &&
           !curl_easy_setopt(curl, CURLOPT_PROXY, "") &&
           !curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) &&
           !curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
}

/* Download the exact HTTP resource in the job without forwarding secrets. */
bool backend_artifact_url(const char *url) {

    CURLU *parts = NULL;
    const char *path = NULL;
    bool ok = false;

    if (!url || strncmp(url, "http://", 7) || strlen(url) > 2048 ||
        strpbrk(url, " \t\r\n#\\")) {
        return false;
    }
    path = strchr(url + 7, '/');
    if (!path || path == url + 7 || !path[1] || path[1] == '?') {
        return false;
    }
    parts = curl_url();
    if (parts) {
        ok = !curl_url_set(parts, CURLUPART_URL, url, CURLU_DISALLOW_USER);
        curl_url_cleanup(parts);
    }
    return ok;
}

bool backend_artifact(CURL *curl, const char *url) {

    return backend_artifact_url(url) && configure(curl, url);
}

static size_t receive(char *ptr, size_t size, size_t count, void *arg) {

    Reply *reply = arg;
    size_t left = sizeof(reply->data) - reply->size;
    size_t length = 0;

    if (!size || count > left / size) {
        return 0;
    }
    length = size * count;
    memcpy(reply->data + reply->size, ptr, length);
    reply->size += length;
    return length;
}

/* Mesh forwards this small JSON exchange through the normal node gateway. */
json_t *backend_check_in(const char *node, json_t *body) {

    const char *allowed = "abcdefghijklmnopqrstuvwxyz0123456789-"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    struct servent *service = NULL;
    char url[128] = {0};
    char *payload = NULL;
    struct curl_slist *headers = NULL;
    CURL *curl = NULL;
    long status = 0;
    int n = 0;
    Reply reply = {0};
    json_t *result = NULL;

    if (!node || strlen(node) != 23 || strspn(node, allowed) != 23 ||
        !json_is_object(body)) {
        return NULL;
    }
    service = getservbyname(SERVICE_UKAMA, "tcp");
    if (!service || !service->s_port) {
        return NULL;
    }
    n = snprintf(url, sizeof(url),
                 "http://127.0.0.1:%u/node/v1/recovery/nodes/%s",
                 (unsigned)ntohs(service->s_port), node);
    if (n <= 0 || (size_t)n >= sizeof(url)) {
        return NULL;
    }
    curl = curl_easy_init();
    if (!curl) {
        return NULL;
    }
    payload = json_dumps(body, JSON_COMPACT);
    headers = curl_slist_append(NULL, "Content-Type: application/json");
    if (payload && headers && configure(curl, url) &&
        !curl_easy_setopt(curl, CURLOPT_USERAGENT, "recovery") &&
        !curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) &&
        !curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload) &&
        !curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 2L) &&
        !curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L) &&
        !curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive) &&
        !curl_easy_setopt(curl, CURLOPT_WRITEDATA, &reply) &&
        curl_easy_perform(curl) == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    }
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    free(payload);

    if (status != 200 || !reply.size || memchr(reply.data, 0, reply.size)) {
        return NULL;
    }
    result = json_loadb(reply.data, reply.size, JSON_REJECT_DUPLICATES, NULL);
    if (!json_is_object(result) || !json_object_size(result)) {
        json_decref(result);
        return NULL;
    }
    return result;
}
