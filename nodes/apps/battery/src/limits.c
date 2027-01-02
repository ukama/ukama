/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "battery_limits.h"

bool battery_receiving(const BatterySnapshot *snap) {

    int i = 0;

    for (i = 0; i < GROUP_COUNT; i++) {
        if (snap->samples[i].quality == QUALITY_VALID) {
            return true;
        }
    }
    return false;
}

bool battery_complete(const BatterySnapshot *snap) {

    int i = 0;

    for (i = 0; i < GROUP_COUNT; i++) {
        if (snap->samples[i].quality != QUALITY_VALID) {
            return false;
        }
    }
    return true;
}

/* Explain why an action is unavailable without turning a reported enable
 * bit or a positive limit into authority to act. */
const char *limits_reason(const BatterySnapshot *snap, bool charging) {

    const BatterySample *limits = &snap->samples[GROUP_LIMITS];
    const BatterySample *requests = &snap->samples[GROUP_REQUESTS];
    const BatterySample *alarms = &snap->samples[GROUP_ALARMS];
    uint8_t enable = charging ? PYLON_CHARGE_ENABLE : PYLON_DISCHARGE_ENABLE;

    if (snap->state != CAN_ONLINE) {
        return "can_unavailable";
    }
    if (snap->profileMismatch) {
        return "unsupported_profile";
    }
    if (alarms->quality == QUALITY_VALID && alarms->data.protections) {
        return "bms_protection";
    }
    if (limits->quality != QUALITY_VALID) {
        return "limits_unavailable";
    }
    if (charging &&
        (!limits->data.chargeVoltage || !limits->data.chargeCurrent)) {
        return "zero_charge_limit";
    }
    if (!charging && !limits->data.dischargeCurrent) {
        return "zero_discharge_limit";
    }
    if (requests->quality != QUALITY_VALID) {
        return "permissions_unavailable";
    }
    if (!(requests->data.requests & enable)) {
        return "bms_inhibit";
    }
    if (!battery_complete(snap)) {
        return "incomplete_snapshot";
    }
    return "monitor_only";
}
