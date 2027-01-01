/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_WEB_SERVICE_H
#define BATTERY_WEB_SERVICE_H

#include <ulfius.h>

#include "jserdes.h"

typedef struct {
    struct _u_instance instance;
    MetricsStore *store;
    Notifications *notifications;
    Config *config;
} WebService;

int web_service_start(WebService *service);
void web_service_stop(WebService *service);

#endif
