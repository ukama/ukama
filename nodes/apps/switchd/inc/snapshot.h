/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCHD_SNAPSHOT_H
#define SWITCHD_SNAPSHOT_H

#include "types.h"

enum {
    SWITCH_POLL_INFO  = 1U << 0,
    SWITCH_POLL_KPIS  = 1U << 1,
    SWITCH_POLL_PORTS = 1U << 2,
    SWITCH_POLL_ALL   = SWITCH_POLL_INFO | SWITCH_POLL_KPIS | SWITCH_POLL_PORTS
};

typedef struct {
    const char *quality;
    uint64_t observedMs;
    uint64_t ageMs;
    uint64_t maxAgeMs;
} SwitchSignal;

void snapshot_init(SwitchdContext *ctx);
int snapshot_refresh(SwitchdContext *ctx, unsigned int groups);

/* A view owns no live mutex, worker or driver resources. Release with free(). */
SwitchdContext *snapshot_read(SwitchdContext *ctx);
SwitchdContext *snapshot_read_policy(SwitchdContext *ctx);
SwitchSignal snapshot_kpi(const SwitchdContext *view, SwitchKpiField field);
SwitchSignal snapshot_port(const SwitchdContext *view,
                           const SwitchPortState *port, SwitchPortField field);
bool snapshot_ready(const SwitchdContext *ctx, uint64_t nowMs);

#endif
