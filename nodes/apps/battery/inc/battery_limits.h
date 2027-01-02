/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_LIMITS_H
#define BATTERY_LIMITS_H

#include "metrics_store.h"

const char *limits_reason(const BatterySnapshot *snapshot, bool charging);
bool battery_complete(const BatterySnapshot *snapshot);
bool battery_receiving(const BatterySnapshot *snapshot);

#endif
