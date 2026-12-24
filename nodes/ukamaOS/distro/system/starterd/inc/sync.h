/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include "backend.h"
#include "web_service.h"

void sync_poll(StarterContext *ctx);
bool sync_verified(const char *id);
bool sync_challenge(json_t *body);
void sync_end(const char *id);
