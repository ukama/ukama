/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_ALARMS_H
#define BATTERY_ALARMS_H

#include "metrics_store.h"

uint32_t alarms_active(const BatterySnapshot *snapshot);
const char *alarm_name(unsigned index);
const char *alarm_severity(unsigned index);

#endif
