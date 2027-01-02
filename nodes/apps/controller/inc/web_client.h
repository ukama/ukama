/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef WEB_CLIENT_H
#define WEB_CLIENT_H

#include "config.h"
#include "alarms.h"

int get_nodeid_and_type_from_noded(Config *config);

/* Start before the sampler, stop after the last sample. */
void notifications_start(const Config *config);
void notifications_stop(void);
void notifications_stats(uint64_t *dropped, uint64_t *failed);

int alarms_send_notification(const Config *config,
                             AlarmType type,
                             Severity severity,
                             const char *message);

#endif /* WEB_CLIENT_H */
