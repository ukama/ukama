/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef ULAB_UPDATE_LAB_H_
#define ULAB_UPDATE_LAB_H_

#include "event.h"

int update_versions(scenario_t *scenario, world_t *world,
                    const runtime_t *rt, ulab_error_t *err);
int update_preflight(const scenario_t *scenario, const world_t *world,
                     const char *scripts, int live, ulab_error_t *err);
int update_observe(runtime_t *rt, const node_t *node,
                   const event_spec_t *event, const char *step,
                   ulab_error_t *err);
int board_recovery(event_ctx_t *ctx, const event_spec_t *event,
                   ulab_error_t *err);

#endif
