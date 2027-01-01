/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCHD_FIRMWARE_H
#define SWITCHD_FIRMWARE_H

#include "switchd.h"

void firmware_init(SwitchdContext *ctx);
void firmware_stop(void);
bool firmware_tick(SwitchdContext *ctx);
bool firmware_busy(const SwitchFirmware *fw);
int firmware_request(SwitchdContext *ctx, const char *version, int64_t requestId,
                     char *detail, size_t size);

#endif
