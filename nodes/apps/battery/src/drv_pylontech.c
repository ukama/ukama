/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* PYLON low-voltage CAN V1.2 (2018-04-08), legacy short payloads.
 * This decoder never sends frames or grants charging permission. */
#include <stdbool.h>
#include <string.h>

#include "drv_pylontech.h"

/* Provisional 48 V telemetry sanity bounds, not operating limits. Leave
 * room for faults and for a single group of up to 16 modules. */
#define MIN_VOLTAGE    20.0
#define MAX_VOLTAGE    80.0
#define MAX_CURRENT    3200.0
#define MIN_TEMP       (-80.0)
#define MAX_TEMP       150.0
#define MAX_MODULES    16

#define REQUEST_MASK    (PYLON_CHARGE_ENABLE | PYLON_DISCHARGE_ENABLE | \
                         PYLON_FORCE_CHARGE_I | PYLON_FORCE_CHARGE_II | \
                         PYLON_FULL_CHARGE)

#define COMMON_MASK     (PYLON_HIGH_VOLTAGE | PYLON_LOW_VOLTAGE | \
                         PYLON_HIGH_TEMP | PYLON_LOW_TEMP | \
                         PYLON_HIGH_DISCHARGE_CURRENT | \
                         PYLON_HIGH_CHARGE_CURRENT)

static uint16_t read_unsigned(const uint8_t *bytes) {

    return (uint16_t)(bytes[0] | ((uint16_t)bytes[1] << 8));
}

static int read_signed(const uint8_t *bytes) {

    int value = read_unsigned(bytes);

    if (value > INT16_MAX) {
        value -= 65536;
    }

    return value;
}

static bool valid_voltage(double voltage) {

    return voltage >= MIN_VOLTAGE && voltage <= MAX_VOLTAGE;
}

static bool decode_limits(const uint8_t *data, BatteryReading *sample) {

    /* V1.2 leaves bytes 6 and 7 undefined. Ignore them. */
    sample->chargeVoltage = read_unsigned(data) / 10.0;
    sample->chargeCurrent = read_signed(data + 2) / 10.0;
    sample->dischargeCurrent = read_signed(data + 4) / 10.0;

    /* Retain explicit zero limits. A negative limit is never a magnitude. */
    return (sample->chargeVoltage == 0.0 ||
            valid_voltage(sample->chargeVoltage)) &&
           sample->chargeCurrent >= 0.0 &&
           sample->chargeCurrent <= MAX_CURRENT &&
           sample->dischargeCurrent >= 0.0 &&
           sample->dischargeCurrent <= MAX_CURRENT;
}

static bool decode_soc(const uint8_t *data, BatteryReading *sample) {

    sample->soc = read_unsigned(data);
    sample->soh = read_unsigned(data + 2);

    return sample->soc <= 100.0 && sample->soh <= 100.0;
}

static bool decode_pack(const uint8_t *data, BatteryReading *sample) {

    sample->voltage = read_signed(data) / 100.0;
    sample->current = read_signed(data + 2) / 10.0;
    sample->temperature = read_signed(data + 4) / 10.0;

    return valid_voltage(sample->voltage) &&
           sample->current >= -MAX_CURRENT && sample->current <= MAX_CURRENT &&
           sample->temperature >= MIN_TEMP && sample->temperature <= MAX_TEMP;
}

static bool decode_alarms(const uint8_t *data, BatteryReading *sample) {

    sample->protections = read_unsigned(data);
    sample->warnings = read_unsigned(data + 2);
    sample->modules = data[4];

    return data[5] == 'P' && data[6] == 'N' &&
           sample->modules >= 1 && sample->modules <= MAX_MODULES &&
           !(sample->protections & ~(COMMON_MASK | PYLON_SYSTEM_ERROR)) &&
           !(sample->warnings & ~(COMMON_MASK | PYLON_COMM_FAILURE));
}

static bool decode_requests(const uint8_t *data, BatteryReading *sample) {

    sample->requests = data[0];

    return data[1] == 0 && !(sample->requests & ~REQUEST_MASK);
}

DecodeResult pylontech_decode(const struct can_frame *frame,
                              BatteryReading *reading) {

    BatteryReading sample = { .group = GROUP_COUNT };
    unsigned length = 0;
    bool valid = false;

    if (!reading) {
        return DECODE_INVALID;
    }

    *reading = sample;
    if (!frame || (frame->can_id & ~CAN_SFF_MASK)) {
        return DECODE_INVALID;
    }

    length = frame->can_dlc;
    switch (frame->can_id) {
    case PYLON_ID_LIMITS:
        reading->group = GROUP_LIMITS;
        valid = length == 8 && decode_limits(frame->data, &sample);
        break;
    case PYLON_ID_SOC:
        reading->group = GROUP_SOC;
        if (length == 6) {
            return DECODE_UNSUPPORTED;
        }
        valid = length == 4 && decode_soc(frame->data, &sample);
        break;
    case PYLON_ID_PACK:
        reading->group = GROUP_PACK;
        valid = length == 6 && decode_pack(frame->data, &sample);
        break;
    case PYLON_ID_ALARMS:
        reading->group = GROUP_ALARMS;
        valid = length == 7 && decode_alarms(frame->data, &sample);
        break;
    case PYLON_ID_REQUESTS:
        reading->group = GROUP_REQUESTS;
        valid = length == 2 && decode_requests(frame->data, &sample);
        break;
    case PYLON_ID_VENDOR:
        reading->group = GROUP_VENDOR;
        if (length == 8 && memcmp(frame->data, "PYLON   ", 8)) {
            return DECODE_UNSUPPORTED;
        }
        valid = length == 8;
        break;
    case PYLON_ID_35A:
    case PYLON_ID_35F:
        return DECODE_UNSUPPORTED;
    default:
        return DECODE_UNKNOWN;
    }

#ifdef CAN_MAX_RAW_DLC
    if (length == 8 && frame->len8_dlc > 8) {
        return DECODE_INVALID;
    }
#endif
    if (!valid) {
        if (length == 8 && reading->group != GROUP_LIMITS &&
            reading->group != GROUP_VENDOR) {
            return DECODE_UNSUPPORTED;
        }
        return DECODE_INVALID;
    }

    sample.group = reading->group;
    *reading = sample;
    return DECODE_OK;
}
