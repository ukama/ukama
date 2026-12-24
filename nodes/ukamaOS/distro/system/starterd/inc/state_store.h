/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include "config.h"
#include "space.h"
#include "actions.h"

json_t *state_store_pending(void);
bool state_store_ack(const char *id);
void state_store_reject(json_t *command, int code);
bool state_store_confirm(json_int_t *pending, json_int_t ack);
json_t *state_store_get(const char *id);
/* 202 reserves the operation, 200 replays an existing receipt. */
int state_store_accept(const Action *action, const App *app,
                       bool busy, json_t **receipt);
bool state_store_trial(Space *spaces, json_int_t id, App **target);
bool state_store_load(Config *config, Space *spaceList);
bool state_store_save(Config *config, Space *spaceList);
