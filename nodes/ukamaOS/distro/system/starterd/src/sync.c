/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <pthread.h>
#include <string.h>

#include "sync.h"
#include "state_store.h"
#include "update.h"

/* One update owns the candidate. Only the main thread performs network I/O. */
typedef struct {
    char id[UPDATE_ID_SIZE];
    char nonce[UPDATE_ID_SIZE];
    char challenge[UPDATE_ID_SIZE];
    bool verified;
} Probe;

static Probe probe;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/* Start the round trip only after the supervisor has seen a healthy trial. */
bool sync_verified(const char *id) {

    bool ok = false;

    pthread_mutex_lock(&lock);
    if (strcmp(probe.id, id)) {
        memset(&probe, 0, sizeof(probe));
        if (update_new_id(probe.nonce)) {
            strcpy(probe.id, id);
        }
    }
    ok = probe.verified;
    pthread_mutex_unlock(&lock);
    return ok;
}

void sync_end(const char *id) {

    pthread_mutex_lock(&lock);
    if (!strcmp(probe.id, id)) {
        memset(&probe, 0, sizeof(probe));
    }
    pthread_mutex_unlock(&lock);
}

/* Only a challenge for the running trial is accepted over the Mesh route. */
bool sync_challenge(json_t *body) {

    const char *id = NULL;
    const char *value = NULL;
    bool accepted = false;

    if (json_unpack(body, "{s:s,s:s!}", "operationId", &id,
                    "challenge", &value) || !*id || strlen(value) != 32 ||
        strspn(value, "0123456789abcdef") != 32) {
        return false;
    }
    pthread_mutex_lock(&lock);
    if (!strcmp(probe.id, id) && !strcmp(probe.nonce, value) &&
        !probe.verified) {
        strcpy(probe.challenge, value);
        accepted = true;
    }
    pthread_mutex_unlock(&lock);
    return accepted;
}

static bool verify_trial(void) {

    Probe current = {0};
    BackendReply response = {0};
    json_t *body = NULL;
    bool verified = false;

    pthread_mutex_lock(&lock);
    current = probe;
    probe.challenge[0] = '\0';
    pthread_mutex_unlock(&lock);
    if (!*current.id || current.verified) {
        return false;
    }

    body = json_pack("{s:s,s:s,s:s}", "operationId", current.id,
                     "nonce", current.nonce, "challenge", current.challenge);
    if (body && *current.challenge) {
        verified = backend_post("/v1/updates/probe", body);
    } else if (body) {
        backend_call("/v1/updates/probe", body, &response);
    }
    json_decref(body);

    pthread_mutex_lock(&lock);
    if (verified && !strcmp(probe.id, current.id) &&
        !strcmp(probe.nonce, current.nonce)) {
        probe.verified = true;
    }
    pthread_mutex_unlock(&lock);
    return true;
}

static void receive_update(StarterContext *ctx) {

    BackendReply reply = {0};
    json_t *body = NULL;
    const char *id = NULL;
    const char *digest = NULL;
    int code = 0;

    if (backend_call("/v1/updates/next", NULL, &reply) != 200) {
        return;
    }
    body = json_loadb(reply.data, reply.size, JSON_REJECT_DUPLICATES, NULL);
    id = json_string_value(json_object_get(body, "operationId"));
    digest = json_string_value(json_object_get(body, "sha256"));
    if (update_id_valid(id) && update_digest_valid(digest)) {
        code = web_service_update(ctx, body);
        if (code == 400 || code == 403 || code == 404 || code == 409) {
            state_store_reject(body, code);
        }
    }
    json_decref(body);
}

/* Each pass makes at most one bounded request. An offline backend cannot
 * block the supervisor or change the node's boot decision.
 */
void sync_poll(StarterContext *ctx) {

    static time_t next = 0;
    static unsigned slot = 0;
    time_t now = health_now();
    json_t *record = NULL;

    if (!backend_enabled() || now < next) {
        return;
    }
    next = now + 2;
    if (verify_trial()) {
        return;
    }
    next = now + 4;
    slot = (slot + 1) % 3;
    if (slot == 1) {
        state_store_confirm();
    } else if (slot == 2) {
        record = state_store_pending();
        if (record && backend_post("/v1/updates/result", record)) {
            state_store_ack(record);
        }
        json_decref(record);
    } else if (ctx->bootCompleted && !ctx->updateInProgress) {
        receive_update(ctx);
    }
}
