/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <curl/curl.h>
#include <jansson.h>

typedef struct {
    char data[16385];
    size_t size;
} BackendReply;

bool backend_enabled(void);
bool backend_artifact_url(const char *url, const char *digest);
bool backend_artifact(CURL *curl, const char *url, const char *digest,
                      struct curl_slist **headers);
int backend_call(const char *path, json_t *body, BackendReply *reply);
bool backend_repair(json_t *receipt, const char *phase, const char *reason);
bool backend_post(const char *path, json_t *body);
