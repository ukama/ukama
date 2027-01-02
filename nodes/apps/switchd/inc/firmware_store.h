/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCHD_FIRMWARE_STORE_H
#define SWITCHD_FIRMWARE_STORE_H

#include "switchd.h"

bool firmware_manifest(const char *dir, SwitchFirmware *fw);
int firmware_image(const char *dir, const SwitchFirmware *fw);
bool firmware_save(const SwitchFirmware *fw);
bool firmware_load(SwitchFirmware *fw);

#endif
