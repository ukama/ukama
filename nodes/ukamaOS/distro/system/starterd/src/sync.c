/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <pthread.h>
#include <string.h>

#include "health.h"
#include "state_store.h"
#include "sync.h"
#include "update.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char operation[UPDATE_ID_SIZE];
static char nonce[UPDATE_ID_SIZE];
static bool verified;

static pthread_mutex_t repairLock = PTHREAD_MUTEX_INITIALIZER;
static json_int_t pendingRepair;

/* Only a locally healthy trial can request a Mesh round trip. */
bool sync_verified(const char *id) {

    bool ok = false;

    pthread_mutex_lock(&lock);
    if (strcmp(operation, id)) {
        verified = false;
        if (update_new_id(nonce)) {
            strcpy(operation, id);
        } else {
            operation[0] = '\0';
        }
    }
    ok = verified;
    pthread_mutex_unlock(&lock);
    return ok;
}

void sync_end(const char *id) {

    pthread_mutex_lock(&lock);
    if (!strcmp(operation, id)) {
        operation[0] = '\0';
        nonce[0] = '\0';
        verified = false;
    }
    pthread_mutex_unlock(&lock);
}

/* The nonce leaves in a health report and returns via the command route. */
bool sync_challenge(json_t *body) {

    const char *id = NULL;
    const char *value = NULL;
    bool ok = false;

    if (json_unpack(body, "{s:s,s:s!}", "operationId", &id,
                    "challenge", &value) || !update_id_valid(id)) {
        return false;
    }
    pthread_mutex_lock(&lock);
    if (!strcmp(operation, id) && !strcmp(nonce, value)) {
        verified = true;
        ok = true;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

/* Persist healthd's decision even when Lookout and Mesh are offline. */
void sync_poll(void) {

    static bool recorded = false;
    static time_t next = 0;
    time_t now = health_now();

    if (recorded || now < next) {
        return;
    }
    next = now + 5;
    pthread_mutex_lock(&repairLock);
    recorded = state_store_confirm(&pendingRepair, 0);
    pthread_mutex_unlock(&repairLock);
}

void sync_status(json_t *meta) {

    json_t *update = NULL;
    json_t *repair = NULL;

    pthread_mutex_lock(&lock);
    if (*operation && !verified) {
        update = json_pack("{s:s,s:s,s:s}", "operationId", operation,
                           "result", "pending", "nonce", nonce);
    }
    pthread_mutex_unlock(&lock);
    if (!update) {
        update = state_store_pending();
    }
    if (update) {
        json_object_set_new(meta, "update", update);
    }

    pthread_mutex_lock(&repairLock);
    if (pendingRepair) {
        repair = json_pack("{s:I,s:s}", "repairId", pendingRepair,
                           "phase", "confirmed");
    }
    pthread_mutex_unlock(&repairLock);
    if (repair) {
        json_object_set_new(meta, "repair", repair);
    }
}

bool sync_ack(json_t *body) {

    const char *id = NULL;
    const char *phase = NULL;
    json_int_t repair = 0;
    bool ok = true;

    if (json_unpack(body, "{s?:s,s?:I,s?:s!}", "operationId", &id,
                    "repairId", &repair, "phase", &phase)) {
        return false;
    }
    if ((!id && !phase) || (id && !update_id_valid(id)) ||
        (phase && (repair <= 0 || strcmp(phase, "confirmed"))) ||
        (!phase && json_object_get(body, "repairId"))) {
        return false;
    }
    if (id) {
        ok = state_store_ack(id);
    }
    if (repair) {
        pthread_mutex_lock(&repairLock);
        if (repair != pendingRepair ||
            !state_store_confirm(&pendingRepair, repair)) {
            ok = false;
        }
        pthread_mutex_unlock(&repairLock);
    }
    return ok;
}
