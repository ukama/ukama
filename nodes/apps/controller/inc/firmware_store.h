/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef FIRMWARE_STORE_H
#define FIRMWARE_STORE_H

#include <stdbool.h>
#include <stdint.h>
#include <jansson.h>

/* These are build-time constants. Requests can never supply file paths. */
#if CONTROLLER_VENDOR_TEST == 1
#define FW_DIR       "test-state"
#define FW_PACKAGE   "test-package"
#define FW_SITE_LOCK "test-site.lock"
#else
#define FW_DIR       "/ukama/data/controller/firmware"
#define FW_PACKAGE   "/firmware"
#define FW_SITE_LOCK "/ukama/data/maintenance.lock"
#endif

#define FW_STAGE FW_DIR "/stage"

typedef enum {
    FW_IDLE,
    FW_PREPARING,
    FW_PREPARED,
    FW_APPLYING,
    FW_VERIFYING,
    FW_DONE,
    FW_FAILED,
    FW_REVIEW
} FirmwarePhase;

typedef struct {
    FirmwarePhase phase;
    json_int_t id;
    json_int_t connection;
    json_int_t deadline;
    json_int_t updated;
    char pid[16];
    char serial[32];
    char before[32];
    char target[16];
    char observed[32];
    char digest[65];
    char imageHash[65];
    char toolHash[65];
    char reason[96];
    bool versionVerified;
    bool settingsVerified;
    bool ownerUnknown;
} FirmwareJob;

const char *firmware_phase(FirmwarePhase phase);
json_t *firmware_job_json(const FirmwareJob *job);
int firmware_store_open(void);
bool firmware_store_load(int dir, FirmwareJob *job);
bool firmware_store_save(int dir, const FirmwareJob *job);
bool firmware_authenticated(int dir, const char *authorization);
bool firmware_permitted(int dir, const FirmwareJob *job, bool consume);
int firmware_site_lock(void);

#endif
