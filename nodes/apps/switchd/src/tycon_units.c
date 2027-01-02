/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */


#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "tycon_units.h"

static const char *skip_space(const char *p) {

    while (*p == ' ' || *p == '\t') {
        p++;
    }

    return p;
}

static bool is_digit(char c) {

    return c >= '0' && c <= '9';
}

/* A DisplayString must contain one complete decimal and its unit. */
static int decode_display(const SnmpValue *value, char unit, double *out) {

    const char *start = NULL;
    const char *p = NULL;
    char *end = NULL;
    double number = 0.0;
    double divisor = 1.0;

    if (value->type != SNMP_VALUE_STRING ||
        !memchr(value->stringValue, '\0', sizeof(value->stringValue))) {
        return SWITCHD_ERR_PROTOCOL;
    }

    start = skip_space(value->stringValue);
    p = start;
    if (*p == '+' || (*p == '-' && unit == 'C')) {
        p++;
    }
    if (!is_digit(*p)) {
        return SWITCHD_ERR_PROTOCOL;
    }
    while (is_digit(*p)) {
        p++;
    }
    if (*p == '.') {
        p++;
        if (!is_digit(*p)) {
            return SWITCHD_ERR_PROTOCOL;
        }
        while (is_digit(*p)) {
            p++;
        }
    }

    errno = 0;
    number = strtod(start, &end);
    if (errno || end != p || !isfinite(number)) {
        return SWITCHD_ERR_PROTOCOL;
    }

    p = skip_space(p);
    if (unit == 'C' && strncmp(p, "\xC2\xB0", 2) == 0) {
        p += 2;
    } else if (unit != 'C' && *p == 'm') {
        divisor = 1000.0;
        p++;
    }
    if (*p != unit || *skip_space(p + 1) != '\0') {
        return SWITCHD_ERR_PROTOCOL;
    }

    *out = number / divisor;
    return SWITCHD_OK;
}

int tycon_decode_kpi(TyconProfile profile, SwitchKpiField field,
                     const SnmpValue *value, double *out) {

    if (!out || !value) {
        return SWITCHD_ERR_INVAL;
    }

    *out = NAN;
    switch (field) {
    case SWITCH_KPI_POE_TOTAL:
    case SWITCH_KPI_POE_BUDGET:
        /* The two aggregate PoE objects are Integer32 in watts. */
        if (value->type != SNMP_VALUE_INT ||
            value->intValue < 0 || value->intValue > INT32_MAX) {
            return SWITCHD_ERR_PROTOCOL;
        }
        *out = (double)value->intValue;
        return SWITCHD_OK;
    case SWITCH_KPI_SYSTEM_TEMP:
    case SWITCH_KPI_AMBIENT_TEMP:
        return decode_display(value, 'C', out);
    case SWITCH_KPI_SYSTEM_POWER:
        /* This is the switch-reported value. DC input scope is unproven. */
        return decode_display(value, 'W', out);
    case SWITCH_KPI_SYSTEM_CURRENT:
        return decode_display(value, 'A', out);
    case SWITCH_KPI_INPUT_VOLTAGE:
        /* Only the bundled emulator defines PowerIn as the input voltage. */
        if (profile == TYCON_EMULATOR) {
            return decode_display(value, 'V', out);
        }
        return SWITCHD_ERR_UNSUPPORTED;
    default:
        return SWITCHD_ERR_UNSUPPORTED;
    }
}

int tycon_decode_port(TyconProfile profile, SwitchPortField field,
                      uint32_t raw, double *out) {

    if (!out) {
        return SWITCHD_ERR_INVAL;
    }
    *out = NAN;
    if (raw > INT32_MAX) {
        return SWITCHD_ERR_PROTOCOL;
    }

    /* The hardware MIB specifies Integer32 without a unit or scale. */
    if (profile != TYCON_EMULATOR) {
        return SWITCHD_ERR_UNSUPPORTED;
    }

    switch (field) {
    case SWITCH_PORT_POWER:
        *out = (double)raw;
        break;
    case SWITCH_PORT_CURRENT:
        *out = (double)raw / 1000.0;
        break;
    case SWITCH_PORT_VOLTAGE:
        *out = (double)raw / 10.0;
        break;
    default:
        return SWITCHD_ERR_UNSUPPORTED;
    }

    return SWITCHD_OK;
}
