/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef TEST_VEDIRECT_PEER_H
#define TEST_VEDIRECT_PEER_H

#include <math.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "drv_victron.h"
#include "metrics_store.h"

void require(bool ok, const char *what);
void check(bool ok, const char *what);
int open_peer(VictronCtx *ctx);
size_t make_frame(char *dst, size_t capacity, const char *fields);
void send_bytes(int fd, const char *bytes, size_t length);
void sample(int fd, VictronCtx *ctx, ControllerData *out, const char *fields);

int plug_peer(const char *link);
void send_frame(int fd, const char *fields);

#endif /* TEST_VEDIRECT_PEER_H */
