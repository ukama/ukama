/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */


#ifndef SWITCHD_TYCON_UNITS_H
#define SWITCHD_TYCON_UNITS_H

#include "snmp_client.h"
#include "types.h"

typedef enum {
    TYCON_UNQUALIFIED = 0,
    TYCON_EMULATOR
} TyconProfile;

int tycon_decode_kpi(TyconProfile profile, SwitchKpiField field,
                     const SnmpValue *value, double *out);
int tycon_decode_port(TyconProfile profile, SwitchPortField field,
                      uint32_t raw, double *out);

#endif
