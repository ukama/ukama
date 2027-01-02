/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCHD_DRIVER_H
#define SWITCHD_DRIVER_H

#include "types.h"

typedef struct {
    int (*init)(SwitchdContext *ctx);
    void (*cleanup)(SwitchdContext *ctx);
    int (*probe)(SwitchdContext *ctx);
    int (*refresh_info)(SwitchdContext *ctx,
                        SwitchInfo *info,
                        SwitchCapabilities *caps);
    /*
     * A successful read can be partial. Check quality.valid per field.
     * Rows are compact and keyed by id, never by position. updatedAt
     * records collection time, not freshness of every measurement.
     */
    int (*refresh_ports)(SwitchdContext *ctx,
                         SwitchPortState *ports,
                         uint32_t *count);
    int (*refresh_kpis)(SwitchdContext *ctx, SwitchKpis *kpis);
    /* Direct GETs bypass the cache. Uptime is in hundredths of a second. */
    int (*get_uptime)(SwitchdContext *ctx, uint32_t *ticks);
    int (*get_port_admin)(SwitchdContext *ctx, uint32_t portId, bool *up);
    int (*get_port_poe)(SwitchdContext *ctx, uint32_t portId, bool *on);
    /* Success requires a matching readback of the configured state. */
    int (*set_port_admin)(SwitchdContext *ctx, uint32_t portId, bool up);
    int (*set_port_poe)(SwitchdContext *ctx, uint32_t portId, bool on);
    int (*save_config)(SwitchdContext *ctx);
    int (*reboot_switch)(SwitchdContext *ctx);
    int (*firmware_prepare)(SwitchdContext *ctx, const char *ip,
                            const char *filename);
    int (*firmware_execute)(SwitchdContext *ctx);
    int (*firmware_status)(SwitchdContext *ctx, int *status);
} SwitchDriverOps;

struct SwitchDriver {
    const char *name;
    SwitchDriverOps ops;
    void *priv;
};

int driver_init(SwitchdContext *ctx);
void driver_cleanup(SwitchdContext *ctx);

#endif
