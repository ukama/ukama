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
#include "app.h"
#include "space.h"
#include "actions.h"
#include "web_service.h"

typedef struct Supervisor Supervisor;

Supervisor* supervisor_start(Config *config,
                             Space *spaceList,
                             ActionQueue *queue,
                             StarterContext *ctx);

void supervisor_stop(Supervisor *s);

int supervisor_update(Supervisor *s, Action *action, json_t **receipt);
bool supervisor_start_app(Supervisor *s, App *app);
bool supervisor_stop_app(Supervisor *s, App *app, AppReason reason);
bool supervisor_submit(Supervisor *s, Action *action);
