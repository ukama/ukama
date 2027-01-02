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

#include "switchemu.h"
#include "tftp_client.h"

/* Count received bytes without writing a firmware image to the host. */
static size_t receive_data(char *data, size_t size, size_t count, void *arg) {

    size_t *received = arg;
    size_t bytes = size * count;

    (void)data;
    *received += bytes;
    return bytes;
}

int tftp_pull(const char *localIp, const char *address, const char *filename) {

    CURL *curl = NULL;
    CURLcode result = CURLE_OK;
    const char *override = getenv("SWITCHEMU_PULL_PORT");
    char *end = NULL;
    char url[128] = {0};
    long port = 69;
    size_t received = 0;
    int n = 0;

    if (override) {
        port = strtol(override, &end, 10);
        if (*end || port < 1 || port > 65535) {
            return STATUS_NOK;
        }
    }
    n = snprintf(url, sizeof(url), "tftp://%s:%ld/%s", address, port, filename);
    if (n <= 0 || (size_t)n >= sizeof(url)) {
        return STATUS_NOK;
    }
    curl = curl_easy_init();
    if (!curl) {
        return STATUS_NOK;
    }
    if (strcmp(localIp, "0.0.0.0")) {
        curl_easy_setopt(curl, CURLOPT_INTERFACE, localIp);
    }
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_PROXY, "");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_TFTP_NO_OPTIONS, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_data);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &received);
    result = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    fprintf(stderr, "TFTP file=%s bytes=%zu result=%s\n",
            filename, received, curl_easy_strerror(result));
    return result == CURLE_OK && received ? STATUS_OK : STATUS_NOK;
}
