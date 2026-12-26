/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <time.h>
#include <sys/types.h>
#include "starterd.h"

#include "space.h"
#include "policy.h"
#include "update.h"

typedef struct App {
    char *space;
    char *name;
    char *service;
    char *tag;

    char *cmd;
    char **argv;
    int argc;

    char **envp;
    int envc;

    char *workdir;
    char *lifecycleGuard;
    bool guardActive;
    unsigned long long guardToken;

    int port;

    pid_t pid;
    pid_t pgid;
    pid_t lastPid;
    pid_t lastPgid;
    uint32_t generation;

    AppState state;
    AppReason reason;
    InstallState installState;

    int lastExitCode;
    int lastExitSignal;
    time_t lastStartTime;
    time_t lastExitTime;

    int restartCount;
    bool restartExhausted;
    time_t stableSince;
    int nextBackoffSec;
    time_t restartAt;

    char *lastGoodTag;

    HealthPolicy health;
    UpdatePolicy updatePolicy;
    Update update;
    Stage *stage;
    bool intentionallyStopped;
    bool recoveryRequested;
    bool localAlive;
    unsigned localMisses;
    time_t localChecked;
    time_t lastMiss;
    bool initialProbe;
    time_t localStart;

    bool readinessRequired;
    uint32_t readinessGeneration;
    AppReadinessState readinessState;
    int readinessHttpStatus;
    time_t readinessSince;
    time_t readinessCheckedAt;
    char readinessReason[STARTERD_READY_REASON_LEN];
    char readinessRequestId[STARTERD_REQUEST_ID_LEN];

    struct App *next;
} App;

App* app_find(Space *spaceList, const char *space, const char *name);
