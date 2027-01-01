/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef DRV_PYLONTECH_H
#define DRV_PYLONTECH_H

#include <linux/can.h>
#include <stdint.h>

#define PYLON_ID_LIMITS    0x351
#define PYLON_ID_SOC       0x355
#define PYLON_ID_PACK      0x356
#define PYLON_ID_ALARMS    0x359
#define PYLON_ID_REQUESTS  0x35C
#define PYLON_ID_VENDOR    0x35E

/* These IDs indicate a different profile. Never infer permissions from them. */
#define PYLON_ID_35A       0x35A
#define PYLON_ID_35F       0x35F

/* V1.2 request flags. These are reported by the BMS, not commands. */
#define PYLON_CHARGE_ENABLE           0x80
#define PYLON_DISCHARGE_ENABLE        0x40
#define PYLON_FORCE_CHARGE_I          0x20
#define PYLON_FORCE_CHARGE_II         0x10
#define PYLON_FULL_CHARGE             0x08

/* V1.2 flags in both little-endian words of 0x359. Bit 11 differs. */
#define PYLON_HIGH_VOLTAGE            0x0002
#define PYLON_LOW_VOLTAGE             0x0004
#define PYLON_HIGH_TEMP               0x0008
#define PYLON_LOW_TEMP                0x0010
#define PYLON_HIGH_DISCHARGE_CURRENT  0x0080
#define PYLON_HIGH_CHARGE_CURRENT     0x0100
#define PYLON_SYSTEM_ERROR            0x0800  /* protections */
#define PYLON_COMM_FAILURE            0x0800  /* warnings */

typedef enum {
    GROUP_LIMITS,
    GROUP_SOC,
    GROUP_PACK,
    GROUP_ALARMS,
    GROUP_REQUESTS,
    GROUP_VENDOR,
    GROUP_COUNT
} BatteryGroup;

typedef enum {
    DECODE_OK,
    DECODE_INVALID,
    DECODE_UNKNOWN,
    DECODE_UNSUPPORTED
} DecodeResult;

typedef struct {
    BatteryGroup group;
    double chargeVoltage;
    double chargeCurrent;
    double dischargeCurrent;
    double soc;
    double soh;
    double voltage;
    double current;     /* Signed amperes in the received direction. */
    double temperature;
    uint16_t protections;
    uint16_t warnings;
    uint8_t modules;
    uint8_t requests;
} BatteryReading;

/* Only DECODE_OK supplies values. A bad known payload identifies the affected
 * group. GROUP_COUNT means the frame did not belong to a V1.2 group. */
DecodeResult pylontech_decode(const struct can_frame *frame,
                              BatteryReading *reading);

#endif
