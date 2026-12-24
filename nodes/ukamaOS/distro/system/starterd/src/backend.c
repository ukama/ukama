/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "backend.h"

#ifndef UKAMA_DATA_DIR
#define UKAMA_DATA_DIR "/ukama/data"
#endif
#define BACKEND_FILE UKAMA_DATA_DIR "/backend.url"
#define NODE_FILE    UKAMA_DATA_DIR "/identity/nodeid"

static bool line(const char *path, char *out, size_t capacity) {

    struct stat st = {0};
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    ssize_t n = 0;

    if (fd < 0) {
        return false;
    }
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) &&
        st.st_size > 0 && st.st_size < (off_t)capacity) {
        n = read(fd, out, st.st_size);
    }
    close(fd);
    if (n <= 0 || n != st.st_size || memchr(out, 0, n)) {
        return false;
    }
    if (out[n - 1] == '\n') {
        n--;
    }
    out[n] = 0;
    return n > 0;
}

/* A and B share one optional lab address on DATA. */
static bool backend_url(char *url, size_t capacity) {

    const char *base = getenv("UKAMA_BACKEND_URL");
    const char *port = NULL;
    char host[INET_ADDRSTRLEN] = {0};
    struct in_addr addr = {0};
    unsigned long number = 0;
    uint32_t ip = 0;
    size_t len = 0;

    if (base && *base) {
        if (strlen(base) >= capacity) {
            return false;
        }
        strcpy(url, base);
    } else if (!line(BACKEND_FILE, url, capacity)) {
        return false;
    }
    if (strncmp(url, "http://", 7)) {
        return false;
    }
    port = strchr(url + 7, ':');
    if (!port) {
        return false;
    }
    len = port - (url + 7);
    if (!len || len >= sizeof(host)) {
        return false;
    }
    memcpy(host, url + 7, len);
    port++;
    if (!*port || *port == '0' || strlen(port) > 5 ||
        strspn(port, "0123456789") != strlen(port)) {
        return false;
    }
    number = strtoul(port, NULL, 10);
    if (number > 65535 || inet_pton(AF_INET, host, &addr) != 1) {
        return false;
    }
    ip = ntohl(addr.s_addr);
    return ip == 0x7f000001 || (ip >> 24) == 10 ||
           (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
}

bool backend_enabled(void) {

    char url[64] = {0};

    return backend_url(url, sizeof(url));
}

/* The Factory ID is a routing field shared by Starter and recovery. */
static bool configure(CURL *curl, const char *url,
                      struct curl_slist **headers) {

    char node[32] = {0};
    char routing[64] = {0};
    struct curl_slist *list = NULL;

    if (!line(NODE_FILE, node, sizeof(node)) || strlen(node) != 23 ||
        strspn(node, "abcdefghijklmnopqrstuvwxyz0123456789-") != 23) {
        return false;
    }
    snprintf(routing, sizeof(routing), "X-Ukama-Node-Id: %s", node);
    list = curl_slist_append(*headers, routing);
    if (!list) {
        return false;
    }
    *headers = list;
#if LIBCURL_VERSION_NUM >= 0x075500
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http")) {
#else
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP)) {
#endif
        return false;
    }
    return !curl_easy_setopt(curl, CURLOPT_URL, url) &&
           !curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list) &&
           !curl_easy_setopt(curl, CURLOPT_PROXY, "") &&
           !curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) &&
           !curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
}

bool backend_artifact_url(const char *url, const char *digest) {

    char base[64] = {0};
    char expected[192] = {0};

    if (!url || !digest || strlen(digest) != 64 ||
        strspn(digest, "0123456789abcdef") != 64 ||
        !backend_url(base, sizeof(base))) {
        return false;
    }
    snprintf(expected, sizeof(expected), "%s/v1/repairs/artifacts/%s",
             base, digest);
    return !strcmp(expected, url);
}

bool backend_artifact(CURL *curl, const char *url, const char *digest,
                      struct curl_slist **headers) {

    return backend_artifact_url(url, digest) && configure(curl, url, headers);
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

int backend_call(const char *path, json_t *body, BackendReply *reply) {

    char base[64] = {0};
    char url[2048] = {0};
    char *payload = NULL;
    struct curl_slist *headers = NULL;
    CURL *curl = NULL;
    long status = 0;
    int n = 0;

    memset(reply, 0, sizeof(*reply));
    if (!path || path[0] != '/' || !backend_url(base, sizeof(base))) {
        return 0;
    }
    n = snprintf(url, sizeof(url), "%s%s", base, path);
    if (n <= 0 || (size_t)n >= sizeof(url)) {
        return 0;
    }
    curl = curl_easy_init();
    if (!curl) {
        return 0;
    }
    if (body) {
        payload = json_dumps(body, JSON_COMPACT);
        headers = curl_slist_append(NULL, "Content-Type: application/json");
        if (!payload || !headers ||
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload)) {
            goto done;
        }
    }
    if (configure(curl, url, &headers) &&
        !curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L) &&
        !curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L) &&
        !curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive) &&
        !curl_easy_setopt(curl, CURLOPT_WRITEDATA, reply) &&
        curl_easy_perform(curl) == CURLE_OK) {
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
