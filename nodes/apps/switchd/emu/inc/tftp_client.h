/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef EMU_TFTP_CLIENT_H
#define EMU_TFTP_CLIENT_H

int tftp_pull(const char *localIp, const char *address, const char *filename);

#endif
