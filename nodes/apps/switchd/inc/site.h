/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCHD_SITE_H
#define SWITCHD_SITE_H

#include "switchd.h"

#define SITE_PORTS 10
#define SITE_COLD_SEC 300
#define SITE_DATA_PATH "/ukama/data/switchd"
#define SITE_PROFILE_PATH "/ukama/configs/switchd/commission.json"

typedef struct {
    char serial[SWITCHD_NAME_LEN];
    char hardware[SWITCHD_NAME_LEN];
    char firmware[SWITCHD_NAME_LEN];
    char names[SITE_PORTS][SWITCHD_NAME_LEN];
    int startWatts[2];
    int settleSec;
    int timeoutSec;
} SiteProfile;

typedef struct {
    char boot[SWITCHD_NAME_LEN];
    char instance[SWITCHD_NAME_LEN];
    char revision[SWITCHD_SHA256_LEN];
    char result[32];
    int64_t lastCycle;
    uint32_t holds;
    uint32_t ticks;
    uint32_t port;
    bool exists;
} SiteState;

typedef struct {
    SiteProfile profile;
    SiteState state;
    SwitchPolicy policy;
    uint32_t ticks;
    bool emulator;
} Site;

const char *site_dir(void);
bool site_profile(SwitchdContext *ctx, Site *site);
bool site_load(Site *site);
bool site_store(const SwitchdContext *ctx, Site *site, const char *result,
                uint32_t port);
#endif
