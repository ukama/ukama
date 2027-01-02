/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCHD_RECONCILE_H
#define SWITCHD_RECONCILE_H

#include "switchd.h"

/* Only the poller advances startup. Mutations share the operation lock. */
void reconcile_tick(SwitchdContext *ctx);
void reconcile_status(SwitchdContext *ctx, JsonObj *root);
int reconcile_manual(SwitchdContext *ctx, uint32_t portId,
                     SwitchPolicyAction action, int offMs, int64_t cycleId,
                     char *detail, size_t size);

#endif
