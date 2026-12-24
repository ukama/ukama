/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <curl/curl.h>
#include <jansson.h>

json_t *backend_check_in(const char *node, json_t *body);
bool backend_artifact_url(const char *url);
bool backend_artifact(CURL *curl, const char *url);
