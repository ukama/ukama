/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "alarms.h"
#include "battery_limits.h"

#define BIT(n) (1u << (n))

enum {
    LINK_LOST,
    BUS_OFF,
    WRONG_PROFILE,
    BAD_FRAME,
    DATA_MISSING,
    LIMITS_MISSING,
    REQUESTS_MISSING,
    BMS_START
};

typedef struct {
    const char *name;
    const char *severity;
    uint16_t protection;
    uint16_t warning;
} Alarm;

static const Alarm alarms[] = {
    [LINK_LOST]        = {"communication_lost", "critical", 0, 0},
    [BUS_OFF]          = {"can_bus_off", "critical", 0, 0},
    [WRONG_PROFILE]    = {"unsupported_profile", "critical", 0, 0},
    [BAD_FRAME]        = {"invalid_data", "warning", 0, 0},
    [DATA_MISSING]     = {"incomplete_snapshot", "warning", 0, 0},
    [LIMITS_MISSING]   = {"limits_unavailable", "critical", 0, 0},
    [REQUESTS_MISSING] = {"permissions_unavailable", "critical", 0, 0},
    [BMS_START] = {"high_voltage", "critical", PYLON_HIGH_VOLTAGE, 0},
    {"low_voltage", "critical", PYLON_LOW_VOLTAGE, 0},
    {"high_temperature", "critical", PYLON_HIGH_TEMP, 0},
    {"low_temperature", "critical", PYLON_LOW_TEMP, 0},
    {"high_discharge_current", "critical", PYLON_HIGH_DISCHARGE_CURRENT, 0},
    {"high_charge_current", "critical", PYLON_HIGH_CHARGE_CURRENT, 0},
    {"system_error", "critical", PYLON_SYSTEM_ERROR, 0},
    {"high_voltage_warning", "warning", 0, PYLON_HIGH_VOLTAGE},
    {"low_voltage_warning", "warning", 0, PYLON_LOW_VOLTAGE},
    {"high_temperature_warning", "warning", 0, PYLON_HIGH_TEMP},
    {"low_temperature_warning", "warning", 0, PYLON_LOW_TEMP},
    {"high_discharge_current_warning", "warning", 0,
     PYLON_HIGH_DISCHARGE_CURRENT},
    {"high_charge_current_warning", "warning", 0, PYLON_HIGH_CHARGE_CURRENT},
    {"bms_communication_warning", "warning", 0, PYLON_COMM_FAILURE}
};

#define ALARM_COUNT (sizeof(alarms) / sizeof(alarms[0]))
_Static_assert(ALARM_COUNT <= 32, "Increase alarm bitset size");

const char *alarm_name(unsigned index) {

    return index < ALARM_COUNT ? alarms[index].name : NULL;
}

const char *alarm_severity(unsigned index) {

    return index < ALARM_COUNT ? alarms[index].severity : NULL;
}

uint32_t alarms_active(const BatterySnapshot *snap) {

    const BatteryReading *last = &snap->samples[GROUP_ALARMS].data;
    uint32_t active = 0;
    unsigned i = 0;
    bool grace = snap->nowMs - snap->openedMs < snap->maxAgeMs;

    /* Never clear a protection or warning just because 0x359 went silent. */
    for (i = BMS_START; i < ALARM_COUNT; i++) {
        if ((last->protections & alarms[i].protection) ||
            (last->warnings & alarms[i].warning)) {
            active |= BIT(i);
        }
    }

    /* Reopening the port is not evidence that missing data came back. */
    if (snap->samples[GROUP_LIMITS].quality != QUALITY_VALID) {
        active |= snap->alarms & BIT(LIMITS_MISSING);
    }
    if (snap->samples[GROUP_REQUESTS].quality != QUALITY_VALID) {
        active |= snap->alarms & BIT(REQUESTS_MISSING);
    }
    if (!battery_complete(snap)) {
        active |= snap->alarms & BIT(DATA_MISSING);
    }
    if (snap->state != CAN_ONLINE) {
        active |= BIT(LINK_LOST);
        if (snap->state == CAN_BUS_OFF) {
            active |= BIT(BUS_OFF);
        }
        return active;
    }
    if (snap->profileMismatch) {
        return active | BIT(WRONG_PROFILE);
    }

    for (i = 0; i < GROUP_COUNT; i++) {
        if (snap->samples[i].quality == QUALITY_INVALID) {
            active |= BIT(BAD_FRAME);
        }
    }

    if (!battery_receiving(snap)) {
        if (!grace || (snap->alarms & BIT(LINK_LOST))) {
            active |= BIT(LINK_LOST);
        }
    }
    if (!grace && !battery_complete(snap)) {
        active |= BIT(DATA_MISSING);
        if (snap->samples[GROUP_LIMITS].quality != QUALITY_VALID) {
            active |= BIT(LIMITS_MISSING);
        }
        if (snap->samples[GROUP_REQUESTS].quality != QUALITY_VALID) {
            active |= BIT(REQUESTS_MISSING);
        }
    }
    return active;
}
