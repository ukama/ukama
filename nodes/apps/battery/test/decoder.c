/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Synthetic wire data independent of the battery emulator. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "drv_pylontech.h"

static const struct can_frame frames[GROUP_COUNT] = {
    [GROUP_LIMITS] = {
        .can_id = 0x351, .can_dlc = 8,
        .data = { 0x14, 0x02, 0xFA, 0, 0x2C, 0x01, 0xC2, 0x01 }
    },
    [GROUP_SOC] = {
        .can_id = 0x355, .can_dlc = 4, .data = { 75, 0, 99, 0 }
    },
    [GROUP_PACK] = {
        .can_id = 0x356, .can_dlc = 6,
        .data = { 0x88, 0x13, 0x85, 0xFF, 0xCE, 0xFF }
    },
    [GROUP_ALARMS] = {
        .can_id = 0x359, .can_dlc = 7,
        .data = { 0x88, 0x08, 0x04, 0x01, 2, 'P', 'N' }
    },
    [GROUP_REQUESTS] = {
        .can_id = 0x35C, .can_dlc = 2, .data = { 0xE8, 0 }
    },
    [GROUP_VENDOR] = {
        .can_id = 0x35E, .can_dlc = 8, .data = "PYLON   "
    }
};

static void check(bool ok, const char *name) {

    if (!ok) {
        fprintf(stderr, "FAIL  %s\n", name);
        exit(EXIT_FAILURE);
    }
    printf("PASS  %s\n", name);
}

static void check_payloads(void) {

    BatteryReading sample = {0};
    struct can_frame frame = {0};
    unsigned group = 0;
    unsigned length = 0;
    DecodeResult expected = DECODE_INVALID;

    for (group = 0; group < GROUP_COUNT; group++) {
        frame = frames[group];
        for (length = 0; length <= 15; length++) {
            frame.can_dlc = length;
            if (length == frames[group].can_dlc) {
                expected = DECODE_OK;
            } else if (length == 8 || (group == GROUP_SOC && length == 6)) {
                expected = DECODE_UNSUPPORTED;
            } else {
                expected = DECODE_INVALID;
            }
            if (pylontech_decode(&frame, &sample) != expected ||
                sample.group != group) {
                fprintf(stderr, "Unexpected decode at ID %03X DLC %u\n",
                        frame.can_id, length);
                exit(EXIT_FAILURE);
            }
        }
    }
    check(true, "Only exact legacy lengths decode, "
                "alternate profiles stay unsupported");

    check(pylontech_decode(&frames[GROUP_LIMITS], &sample) == DECODE_OK &&
          sample.chargeVoltage == 53.2 && sample.chargeCurrent == 25.0 &&
          sample.dischargeCurrent == 30.0,
          "Little-endian limits, ignoring bytes 6 and 7");
    frame = (struct can_frame){ .can_id = 0x351, .can_dlc = 8 };
    check(pylontech_decode(&frame, &sample) == DECODE_OK &&
          !sample.chargeVoltage && !sample.chargeCurrent &&
          !sample.dischargeCurrent,
          "Explicit zero limits survive decoding");

    check(pylontech_decode(&frames[GROUP_SOC], &sample) == DECODE_OK &&
          sample.soc == 75 && sample.soh == 99, "Whole percent SOC and SOH");
    frame = frames[GROUP_SOC];
    frame.data[0] = 0;
    frame.data[2] = 100;
    check(pylontech_decode(&frame, &sample) == DECODE_OK &&
          sample.soc == 0 && sample.soh == 100,
          "Valid zero and full percentages");

    frame = frames[GROUP_PACK];
    check(pylontech_decode(&frame, &sample) == DECODE_OK &&
          sample.voltage == 50.0 && sample.current == -12.3 &&
          sample.temperature == -5.0,
          "Signed current and temperature retain the wire sign");
    frame.data[2] = 123;
    frame.data[3] = 0;
    frame.data[4] = 0;
    frame.data[5] = 0;
    check(pylontech_decode(&frame, &sample) == DECODE_OK &&
          sample.current == 12.3 && sample.temperature == 0,
          "Positive current and real zero temperature");

    check(pylontech_decode(&frames[GROUP_ALARMS], &sample) == DECODE_OK &&
          sample.protections == (PYLON_SYSTEM_ERROR |
                                 PYLON_HIGH_DISCHARGE_CURRENT |
                                 PYLON_HIGH_TEMP) &&
          sample.warnings == (PYLON_LOW_VOLTAGE | PYLON_HIGH_CHARGE_CURRENT) &&
          sample.modules == 2,
          "Distinct protection and warning words with module count");
    check(pylontech_decode(&frames[GROUP_REQUESTS], &sample) == DECODE_OK &&
          sample.requests == (PYLON_CHARGE_ENABLE | PYLON_DISCHARGE_ENABLE |
                              PYLON_FORCE_CHARGE_I | PYLON_FULL_CHARGE),
          "Preserve BMS request bits");
    frame = frames[GROUP_REQUESTS];
    frame.data[0] = 0;
    check(pylontech_decode(&frame, &sample) == DECODE_OK && !sample.requests,
          "Both BMS enables can be explicitly clear");
}

static void check_bad_byte(BatteryGroup group, unsigned offset, uint8_t value,
                           const char *name) {

    struct can_frame frame = frames[group];
    BatteryReading sample = { .soc = 50, .current = 1, .requests = 0xC0 };

    frame.data[offset] = value;
    check(pylontech_decode(&frame, &sample) == DECODE_INVALID &&
          sample.group == group && !sample.voltage && !sample.current &&
          !sample.soc && !sample.chargeVoltage &&
          !sample.modules && !sample.requests,
          name);
}

int main(void) {

    BatteryReading sample = {0};
    struct can_frame frame = frames[GROUP_VENDOR];

    check_payloads();
    check_bad_byte(GROUP_SOC, 0, 101, "SOC above 100 percent");
    check_bad_byte(GROUP_SOC, 3, 1, "Invalid SOH high byte");
    check_bad_byte(GROUP_PACK, 1, 0xFF, "Negative pack voltage");
    check_bad_byte(GROUP_PACK, 3, 0x7F, "Implausible pack current");
    check_bad_byte(GROUP_PACK, 5, 0x80, "Implausible temperature");
    check_bad_byte(GROUP_LIMITS, 1, 0xFF, "Implausible charge voltage");
    check_bad_byte(GROUP_LIMITS, 3, 0xFF, "Negative charge limit");
    check_bad_byte(GROUP_LIMITS, 5, 0xFF, "Negative discharge limit");
    check_bad_byte(GROUP_ALARMS, 4, 0, "Zero module count");
    check_bad_byte(GROUP_ALARMS, 4, 17, "Too many modules for a single group");
    check_bad_byte(GROUP_ALARMS, 6, 'X', "Missing PN marker");
    check_bad_byte(GROUP_ALARMS, 1, 2, "Unknown protection bit");
    check_bad_byte(GROUP_ALARMS, 2, 1, "Unknown warning bit");
    check_bad_byte(GROUP_REQUESTS, 0, 1, "Reserved request bit");
    check_bad_byte(GROUP_REQUESTS, 1, 1, "Unexpected request extension");

    frame.data[7] = 'X';
    check(pylontech_decode(&frame, &sample) == DECODE_UNSUPPORTED &&
          sample.group == GROUP_VENDOR, "Reject a manufacturer prefix match");
    frame.can_id = 0x35A;
    check(pylontech_decode(&frame, &sample) == DECODE_UNSUPPORTED &&
          sample.group == GROUP_COUNT, "Do not map 35A to legacy alarms");
    frame.can_id = 0x35F;
    check(pylontech_decode(&frame, &sample) == DECODE_UNSUPPORTED &&
          sample.group == GROUP_COUNT, "Do not map 35F to charge permission");
    frame.can_id = 0x305;
    check(pylontech_decode(&frame, &sample) == DECODE_UNKNOWN &&
          sample.group == GROUP_COUNT,
          "Host heartbeat is not a battery reading");

    frame = frames[GROUP_LIMITS];
    frame.can_id = CAN_EFF_FLAG | 0x351;
    check(pylontech_decode(&frame, &sample) == DECODE_INVALID &&
          sample.group == GROUP_COUNT,
          "Reject extended IDs with matching low bits");
    frame.can_id = CAN_RTR_FLAG | 0x351;
    check(pylontech_decode(&frame, &sample) == DECODE_INVALID,
          "Reject remote requests");
    frame.can_id = CAN_ERR_FLAG | 0x351;
    check(pylontech_decode(&frame, &sample) == DECODE_INVALID,
          "Reject CAN errors");
#ifdef CAN_MAX_RAW_DLC
    frame = frames[GROUP_LIMITS];
    frame.len8_dlc = 9;
    check(pylontech_decode(&frame, &sample) == DECODE_INVALID &&
          sample.group == GROUP_LIMITS, "Reject raw DLC above 8");
#endif
    check(pylontech_decode(NULL, &sample) == DECODE_INVALID &&
          pylontech_decode(&frame, NULL) == DECODE_INVALID,
          "Check missing input and output");
    return EXIT_SUCCESS;
}
