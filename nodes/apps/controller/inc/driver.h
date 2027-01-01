/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef DRIVER_H
#define DRIVER_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "controllerd.h"

#define CONTROLLER_SERIAL_SIZE 32
#define CONTROLLER_PID_SIZE    16

/* Several blocks can arrive in one millisecond. Match derived readings
 * by frame number so their inputs come from the same block. */
typedef enum {
    FIELD_VOLTAGE,
    FIELD_CURRENT,
    FIELD_PV_VOLTAGE,
    FIELD_PV_POWER,
    FIELD_YIELD_TOTAL,
    FIELD_YIELD_TODAY,
    FIELD_TEMPERATURE,
    FIELD_STATE,
    FIELD_ERROR,
    FIELD_LOAD,
    FIELD_LOAD_CURRENT,
    FIELD_RELAY,
    FIELD_COUNT
} ControllerField;

typedef struct {
    uint64_t observedMs;
    uint64_t monotonicMs;
    uint32_t frame;
    bool     valid;
} FieldStamp;

typedef struct {
    double      pv_voltage_v;       /* Panel voltage (V) */
    double      pv_current_a;       /* Panel current (A) */
    double      pv_power_w;         /* Panel power (W) */
    double      yield_today_kwh;    /* Daily yield (kWh) */
    double      yield_total_kwh;    /* Total yield (kWh) */

    double      batt_voltage_v;     /* Battery voltage (V) */
    double      batt_current_a;     /* MPPT output (A) for Victron */
    int         batt_soc_pct;       /* State of charge (%), -1 if unavailable */
    ChargeState charge_state;       /* Current charge state */

    char        firmware[32];       /* Firmware version string */
    char        serial[CONTROLLER_SERIAL_SIZE];         /* Serial number */
    char        product_id[CONTROLLER_PID_SIZE];     /* Product ID (hex string) */
    FieldStamp  pidStamp;
    FieldStamp  serialStamp;
    FieldStamp  firmwareStamp;
    double      temperature_c;      /* VE.Direct T, NAN if unavailable */
    uint32_t    error_code;         /* Error/fault code */

    double      absorption_voltage_v;
    double      float_voltage_v;

    bool        load_output_available;
    bool        load_output_state;
    double      load_current_a;

    bool        relay_available;
    bool        relay_state;

    uint64_t    timestamp_ms;      /* Last valid measurement */
    uint64_t    lastFrameMs;       /* Last checksum-valid frame */
    uint64_t    frameMonoMs;
    uint32_t    frame;
    uint32_t    chargeStateRaw;
    FieldStamp  fields[FIELD_COUNT];

    bool        comm_ok;
    int         comm_errors;
} ControllerData;

typedef struct ControllerDriver {
    const char *name;
    const char *description;

    int  (*open)(void *ctx, const char *port, int baud);
    void (*close)(void *ctx);

    int  (*read_data)(void *ctx, ControllerData *out, int stopFd, int delayMs);

    int  (*set_absorption_voltage)(void *ctx, double voltage_v);
    int  (*set_float_voltage)(void *ctx, double voltage_v);
    int  (*set_charge_mode)(void *ctx, int mode);

    int  (*set_relay)(void *ctx, bool state);
    int  (*set_load_output)(void *ctx, bool state);

    size_t ctx_size;
} ControllerDriver;

const ControllerDriver *driver_find(const char *name);
void driver_list_available(void);

extern const ControllerDriver victron_driver;
/* Future: extern const ControllerDriver epever_driver; */

const char *charge_state_str(ChargeState state);
const char *error_code_str(uint32_t code);

#endif /* DRIVER_H */
