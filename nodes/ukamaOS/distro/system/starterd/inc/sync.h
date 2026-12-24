/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <jansson.h>

void sync_poll(void);
void sync_status(json_t *meta);
bool sync_ack(json_t *body);
bool sync_verified(const char *id);
bool sync_challenge(json_t *body);
void sync_end(const char *id);
