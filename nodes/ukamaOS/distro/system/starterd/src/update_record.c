/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <string.h>
#include <sys/random.h>

#include "health.h"
#include "installer.h"
#include "update.h"

static const char *const phases[] = {
    "none", "staging", "trial", "observing", "completed", "rollback",
    "rolledBack", "failed", "rollbackFailed"
};

bool update_id_valid(const char *id) {

    const char *chars = "abcdefghijklmnopqrstuvwxyz"
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-";

    return id && *id && strcmp(id, ".") && strcmp(id, "..") &&
           strlen(id) < UPDATE_ID_SIZE &&
           strspn(id, chars) == strlen(id);
}

bool update_new_id(char *id) {

    const char *hex = "0123456789abcdef";
    unsigned char bytes[16] = {0};
    size_t i = 0;
    ssize_t n = 0;

    do {
        n = getrandom(bytes, sizeof(bytes), 0);
    } while (n < 0 && errno == EINTR);
    if (n != sizeof(bytes)) {
        return false;
    }

    for (i = 0; i < sizeof(bytes); i++) {
        id[i * 2] = hex[bytes[i] >> 4];
        id[i * 2 + 1] = hex[bytes[i] & 15];
    }
    id[sizeof(bytes) * 2] = '\0';
    return true;
}

bool update_digest_valid(const char *digest) {

    return digest && strlen(digest) == 64 &&
           strspn(digest, "0123456789abcdefABCDEF") == 64;
}

bool update_busy(const App *app) {

    UpdatePhase phase = app->update.phase;

    return phase == UPDATE_STAGING || phase == UPDATE_TRIAL ||
           phase == UPDATE_ROLLBACK || app->update.dirty;
}

static const char *outcome(const Update *update) {

    if (update->phase == UPDATE_COMPLETED && update->committed) {
        return "success";
    }
    if (update->phase == UPDATE_STAGING || update->phase == UPDATE_TRIAL ||
        update->phase == UPDATE_OBSERVING || update->phase == UPDATE_ROLLBACK) {
        return "pending";
    }
    return "failed";
}

json_t *update_json(const App *app) {

    const Update *u = &app->update;
    const char *result = outcome(u);
    const char *committed = u->previous;
    const char *active = "";
    bool report = strcmp(result, "pending") != 0;
    bool accepted = u->committed && u->phase != UPDATE_ROLLED_BACK &&
                     u->phase != UPDATE_ROLLBACK_FAILED;

    if (app->pid > 0 && app->tag) {
        active = app->tag;
    }
    if (u->phase == UPDATE_ROLLED_BACK) {
        active = u->previous;
    }

    if (accepted) {
        committed = u->candidate;
    }

    return json_pack("{s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:s,"
                     "s:s,s:b,s:s,s:i,s:I,s:I,s:b,s:i,s:b}",
                     "operationId", u->id,
                     "space", app->space,
                     "name", app->name,
                     "requestedTag", u->requested,
                     "previousTag", u->previous,
                     "candidateTag", u->candidate,
                     "sha256", u->digest,
                     "phase", phases[u->phase],
                     "result", result,
                     "reason", u->reason,
                     "committedTag", committed,
                     "committed", accepted,
                     "activeTag", active,
                     "attempts", (int)u->attempts,
                     "started", (json_int_t)u->started,
                     "until", (json_int_t)u->until,
                     "reportPending", report,
                     "restoreLimit", (int)u->restoreLimit,
                     "recoveryAllowed", u->recoveryAllowed);
}

static bool read_text(json_t *object, const char *key, char *out, size_t size) {

    json_t *field = json_object_get(object, key);
    const char *text = json_string_value(field);
    size_t len = json_string_length(field);

    if (!text || len >= size || len != strlen(text)) {
        return false;
    }
    memcpy(out, text, len + 1);
    return true;
}

static bool read_limits(Update *u, json_t *object) {

    json_t *limit = json_object_get(object, "restoreLimit");
    json_t *allowed = json_object_get(object, "recoveryAllowed");

    /* Older records did not grant explicit recovery permission. */
    if (!limit && !allowed) {
        u->restoreLimit = DEFAULT_RESTARTS + 1;
        u->recoveryAllowed = false;
        return true;
    }
    if (!json_is_integer(limit) || json_integer_value(limit) < 1 ||
        json_integer_value(limit) > MAX_RESTARTS + 1 ||
        !json_is_boolean(allowed)) {
        return false;
    }
    u->restoreLimit = json_integer_value(limit);
    u->recoveryAllowed = json_is_true(allowed);
    return true;
}

static bool read_phase(Update *u, json_t *object) {

    char phase[32] = {0};
    json_t *attempts = json_object_get(object, "attempts");
    json_t *commit = json_object_get(object, "committed");
    json_t *started = json_object_get(object, "started");
    json_t *until = json_object_get(object, "until");
    int i = 0;

    if (!read_limits(u, object) ||
        !read_text(object, "phase", phase, sizeof(phase)) ||
        !json_is_boolean(commit) ||
        !json_is_integer(started) || !json_is_integer(until) ||
        !json_is_integer(attempts) || json_integer_value(attempts) < 0 ||
        json_integer_value(attempts) > u->restoreLimit) {
        return false;
    }

    u->committed = json_is_true(commit);
    u->started = json_integer_value(started);
    u->until = json_integer_value(until);
    u->attempts = json_integer_value(attempts);
    for (i = UPDATE_STAGING; i <= UPDATE_ROLLBACK_FAILED; i++) {
        if (!strcmp(phase, phases[i])) {
            u->phase = i;
            return true;
        }
    }
    return false;
}

/* The saved desired tag remains the predecessor until the commit is durable.
 * Restarting a trial can only return to that predecessor.
 */
bool update_decode(App *app, json_t *object) {

    Update *u = &app->update;
    int64_t now = time(NULL);
    bool active = false;

    if (!read_phase(u, object) ||
        !read_text(object, "operationId", u->id, sizeof(u->id)) ||
        !read_text(object, "requestedTag", u->requested, UPDATE_TAG_SIZE) ||
        !read_text(object, "previousTag", u->previous, sizeof(u->previous)) ||
        !read_text(object, "candidateTag", u->candidate, UPDATE_TAG_SIZE) ||
        !read_text(object, "sha256", u->digest, sizeof(u->digest)) ||
        !read_text(object, "reason", u->reason, sizeof(u->reason))) {
        return false;
    }

    active = u->phase == UPDATE_OBSERVING || u->phase == UPDATE_COMPLETED;
    if (!update_id_valid(u->id) || !installer_valid_tag(u->requested) ||
        (u->digest[0] && !update_digest_valid(u->digest)) ||
        (active && !u->committed) ||
        (u->phase <= UPDATE_TRIAL && u->committed) ||
        (u->phase == UPDATE_FAILED && u->committed)) {
        return false;
    }

    if (u->phase == UPDATE_STAGING) {
        u->phase = UPDATE_FAILED;
        strcpy(u->reason, "interrupted-staging");
    }
    if (u->phase == UPDATE_FAILED) {
        return true;
    }
    if (!installer_valid_tag(u->candidate) ||
        !installer_tag_matches(u->requested, u->candidate) ||
        !installer_valid_tag(u->previous) ||
        installer_tag_matches(u->candidate, u->previous) ||
        strcmp(app->tag, active ? u->candidate : u->previous)) {
        return false;
    }
    if (u->phase == UPDATE_TRIAL) {
        u->phase = UPDATE_ROLLBACK;
        strcpy(u->reason, "interrupted-trial");
    }
    if (u->phase == UPDATE_OBSERVING) {
        if (u->started <= 0 || u->until <= u->started ||
            u->until - u->started > MAX_OBSERVE_SEC) {
            return false;
        }
        if (now < u->started) {
            u->phase = UPDATE_ROLLBACK;
            strcpy(u->reason, "clock-regressed");
        } else if (now >= u->until) {
            u->phase = UPDATE_COMPLETED;
        } else {
            u->deadline = health_now() + (u->until - now);
        }
    }

    return true;
}
