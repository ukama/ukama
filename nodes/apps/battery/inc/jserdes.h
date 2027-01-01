/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_JSERDES_H
#define BATTERY_JSERDES_H

#include <jansson.h>

#include "metrics_store.h"
#include "web_client.h"

typedef enum {
    RESOURCE_PING,
    RESOURCE_VERSION,
    RESOURCE_STATUS,
    RESOURCE_SNAPSHOT,
    RESOURCE_METRICS,
    RESOURCE_LIMITS,
    RESOURCE_ALARMS,
    RESOURCE_DIAGNOSTICS,
    RESOURCE_COUNT
} Resource;

json_t *json_serialize_battery(Resource resource, const BatterySnapshot *snap,
                               const Config *config, Notifications *client);

#endif
