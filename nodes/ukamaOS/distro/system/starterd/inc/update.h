/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <sys/types.h>
#include <jansson.h>

#define UPDATE_ID_SIZE 97
#define UPDATE_TAG_SIZE 128
#define UPDATE_SHA_SIZE 65

typedef enum {
    UPDATE_NONE,
    UPDATE_STAGING,
    UPDATE_TRIAL,
    UPDATE_OBSERVING,
    UPDATE_COMPLETED,
    UPDATE_ROLLBACK,
    UPDATE_ROLLED_BACK,
    UPDATE_FAILED,
    UPDATE_ROLLBACK_FAILED
} UpdatePhase;

typedef struct {
    char id[UPDATE_ID_SIZE];
    char requested[UPDATE_TAG_SIZE];
    char previous[UPDATE_TAG_SIZE];
    char candidate[UPDATE_TAG_SIZE];
    char digest[UPDATE_SHA_SIZE];
    char reason[65];
    UpdatePhase phase;
    bool committed;
    unsigned attempts;
    unsigned restoreLimit;
    bool recoveryAllowed;
    int64_t started;
    int64_t until;

    /* Valid only in this process. Never resume a trial after a reset. */
    time_t deadline;
    uint32_t generation;
    pid_t pid;
    unsigned good;
    time_t checked;
    bool restoring;
    bool dirty;
} Update;

typedef struct Action Action;
typedef struct App App;
typedef struct StarterContext StarterContext;
typedef struct Stage Stage;

bool update_id_valid(const char *id);
bool update_new_id(char *id);
bool update_digest_valid(const char *digest);
json_t *update_json(const App *app);
bool update_decode(App *app, json_t *object);
bool update_busy(const App *app);
void update_init(Update *u, const App *app, const Action *action);
void update_begin(StarterContext *ctx, App *app, Action *action);
bool update_step(StarterContext *ctx, App *app);
bool update_fault(StarterContext *ctx, App *app, const char *reason);
void update_shutdown(App *app);
