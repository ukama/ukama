/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef CONTROLLER_FIRMWARE_H
#define CONTROLLER_FIRMWARE_H

#include <stdatomic.h>

#include "firmware_store.h"
#include "firmware_vendor.h"
#include "sample_loop.h"

typedef enum {
    FW_NONE,
    FW_OBSERVE,
    FW_PROBE,
    FW_PREPARE,
    FW_APPLY
} FirmwareAction;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_t worker;
    atomic_bool stopping;
    const Config *config;
    SampleLoop *sampler;
    MetricsStore *store;
    int dir;
    bool storageReady;
    bool monitoring;
    FirmwareManifest manifest;
    VendorResult release;
    FirmwareJob job;
    FirmwareAction action;
    json_int_t requestedId;
    MetricsSnapshot requested;
    const char *probe;
} Firmware;

int firmware_start(Firmware *fw, SampleLoop *sampler, const Config *config,
                   const ControllerDriver *driver, MetricsStore *store);
void firmware_stop(Firmware *fw);
json_t *firmware_status(Firmware *fw);
int firmware_request(Firmware *fw, FirmwareAction action, json_int_t id,
                     const char **reason);

/* Internal handoff. The worker holds the site lock across transfer and readback. */
bool firmware_commit(Firmware *fw, FirmwareJob *job, FirmwarePhase phase,
                     const char *reason);
void firmware_transfer(Firmware *fw, FirmwareJob *job);
bool firmware_transfer_enabled(const FirmwareManifest *manifest);

#endif
