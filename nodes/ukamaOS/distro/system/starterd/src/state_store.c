/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bootctl.h"
#include "installer.h"
#include "state_store.h"
#include "usys_log.h"

#define STATE_FILE "state.json"
#define STATE_TEMP "state.json.new"
#define MAX_STATE_BYTES (8U << 20)

/* One owner per state directory. Admission and supervisor writes serialize
 * here. HTTP readers use the separate health snapshot.
 */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int directory = -1;
static json_t *saved = NULL;

static bool open_directory(const char *path) {

    char buffer[PATH_MAX] = {0};
    char *p = NULL;
    struct stat st = {0};

    if (!path || !*path || strlen(path) >= sizeof(buffer)) {
        return false;
    }

    strcpy(buffer, path);
    for (p = buffer + 1; *p; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (mkdir(buffer, 0750) && errno != EEXIST) {
            return false;
        }
        *p = '/';
    }
    if (mkdir(buffer, 0750) && errno != EEXIST) {
        return false;
    }

    directory = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    return directory >= 0 && !fstat(directory, &st) &&
           st.st_uid == geteuid() && !(st.st_mode & 0022) &&
           !flock(directory, LOCK_EX | LOCK_NB);
}

static bool write_all(int fd, const char *data) {

    size_t left = strlen(data);
    ssize_t n = 0;

    while (left) {
        n = write(fd, data, left);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        data += n;
        left -= n;
    }

    return fsync(fd) == 0;
}

static bool write_record(int dir, const char *name, const char *temp,
                         json_t *object) {

    int flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
    int fd = -1;
    char *data = json_dumps(object, JSON_COMPACT);
    bool ok = false;

    if (!data || strlen(data) > MAX_STATE_BYTES ||
        (unlinkat(dir, temp, 0) && errno != ENOENT)) {
        goto done;
    }

    fd = openat(dir, temp, flags, 0600);
    if (fd < 0) {
        goto done;
    }
    ok = write_all(fd, data);
    if (close(fd) || !ok ||
        renameat(dir, temp, dir, name)) {
        unlinkat(dir, temp, 0);
        ok = false;
        goto done;
    }

    ok = fsync(dir) == 0;

done:
    free(data);
    return ok;
}

/* Take ownership of next even on failure. Never truncate the last record. */
static bool persist(json_t *next) {

    bool ok = write_record(directory, STATE_FILE, STATE_TEMP, next);

    if (ok) {
        json_decref(saved);
        saved = next;
    } else {
        json_decref(next);
        usys_log_error("state: unable to persist update state");
    }
    return ok;
}

static bool matches(json_t *object, const char *key, const char *expected) {

    const char *value = json_string_value(json_object_get(object, key));

    return value && !strcmp(value, expected);
}

json_t *state_store_get(const char *id) {

    json_t *ops = NULL;
    json_t *entry = NULL;
    json_t *copy = NULL;

    if (!update_id_valid(id)) {
        return NULL;
    }

    pthread_mutex_lock(&lock);
    ops = json_object_get(saved, "operations");
    entry = json_object_get(ops, id);
    if (entry) {
        copy = json_deep_copy(entry);
    }
    pthread_mutex_unlock(&lock);
    return copy;
}

/* Report final decisions only. Rotate past unrelated legacy receipts. */
json_t *state_store_pending(void) {

    static size_t cursor = 0;
    const char *key = NULL;
    json_t *ops = NULL;
    json_t *row = NULL;
    json_t *first = NULL;
    json_t *copy = NULL;
    size_t index = 0;

    pthread_mutex_lock(&lock);
    ops = json_object_get(saved, "operations");
    json_object_foreach(ops, key, row) {
        if (!json_is_true(json_object_get(row, "reportPending")) ||
            !(matches(row, "phase", "completed") ||
              matches(row, "phase", "rolledBack") ||
              matches(row, "phase", "rollbackFailed") ||
              matches(row, "phase", "failed") ||
              matches(row, "phase", "rejected"))) {
            continue;
        }
        if (!first) {
            first = row;
        }
        if (index++ >= cursor) {
            copy = json_deep_copy(row);
            break;
        }
    }
    if (!copy && first) {
        copy = json_deep_copy(first);
        index = 1;
    }
    cursor = index;
    pthread_mutex_unlock(&lock);
    return copy;
}

bool state_store_ack(const char *id) {

    json_t *next = NULL;
    json_t *row = NULL;
    bool ok = false;

    if (!update_id_valid(id)) {
        return false;
    }
    pthread_mutex_lock(&lock);
    next = json_deep_copy(saved);
    row = json_object_get(json_object_get(next, "operations"), id);
    if (json_is_true(json_object_get(row, "reportPending")) &&
        !matches(row, "result", "pending") &&
        !json_object_set_new(row, "reportPending", json_false())) {
        ok = persist(next);
    } else {
        json_decref(next);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

/* Persist pre-admission denials as well. A busy node retries instead. */
void state_store_reject(json_t *command, int code) {

    const char *id = NULL;
    const char *name = NULL;
    const char *tag = NULL;
    const char *sha = NULL;
    char reason[32] = {0};
    json_t *record = NULL;
    json_t *next = NULL;
    json_t *ops = NULL;

    if (json_unpack(command, "{s:s,s:s,s:s,s:s}", "operationId", &id,
                    "name", &name, "tag", &tag, "sha256", &sha) ||
        !update_id_valid(id) || !update_digest_valid(sha) ||
        !*name || strlen(name) >= 128 || strlen(tag) >= UPDATE_TAG_SIZE) {
        return;
    }
    snprintf(reason, sizeof(reason), "admission-%d", code);
    record = json_pack("{s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:b}",
                       "operationId", id, "name", name, "requestedTag", tag,
                       "sha256", sha, "phase", "rejected", "result", "failed",
                       "reason", reason, "reportPending", 1);
    if (!record) {
        return;
    }
    pthread_mutex_lock(&lock);
    next = json_deep_copy(saved);
    ops = json_object_get(next, "operations");
    if (ops && !json_object_get(ops, id) && !json_object_set(ops, id, record)) {
        persist(next);
    } else {
        json_decref(next);
    }
    pthread_mutex_unlock(&lock);
    json_decref(record);
}

/* Keep the predecessor pinned through the observation period. */
static bool pinned(const Action *action, json_t *ops) {

    const char *key = NULL;
    json_t *entry = NULL;

    json_object_foreach(ops, key, entry) {
        if (matches(entry, "space", action->space) &&
            matches(entry, "name", action->name) &&
            (matches(entry, "phase", "observing") ||
             matches(entry, "phase", "rollback") ||
             matches(entry, "phase", "trial"))) {
            return true;
        }
    }
    return false;
}

/* A duplicate is a status lookup. It never enqueues a second install. */
static int reserve(const Action *action, const App *app,
                   bool busy, json_t **receipt) {

    const char *id = action->operationId;
    json_t *ops = json_object_get(saved, "operations");
    json_t *found = json_object_get(ops, id);
    json_t *next = NULL;
    App target = {0};

    if (found) {
        if (!matches(found, "space", action->space) ||
            !matches(found, "name", action->name) ||
            !matches(found, "requestedTag", action->tag) ||
            !matches(found, "sha256", action->digest)) {
            return 409;
        }
        *receipt = json_deep_copy(found);
        return *receipt ? 200 : 503;
    }

    /* Policy applies to new work. Keep existing receipts replayable. */
    if (!app->updatePolicy.enabled) {
        return 403;
    }
    if (busy || pinned(action, ops)) {
        return 423;
    }

    target.space = action->space;
    target.name = action->name;
    update_init(&target.update, app, action);
    *receipt = update_json(&target);

    next = json_deep_copy(saved);
    ops = json_object_get(next, "operations");
    if (!*receipt || !ops ||
        json_object_set_new(ops, id, json_deep_copy(*receipt))) {
        json_decref(next);
        return 503;
    }
    return persist(next) ? 202 : 503;
}

int state_store_accept(const Action *action, const App *app,
                       bool busy, json_t **receipt) {

    int code = 0;

    if (!action || !app || !receipt || !action->space || !action->name ||
        !update_id_valid(action->operationId) ||
        (*action->digest && !update_digest_valid(action->digest)) ||
        !installer_valid_tag(action->tag) ||
        strlen(action->tag) >= UPDATE_TAG_SIZE) {
        return 400;
    }

    pthread_mutex_lock(&lock);
    code = reserve(action, app, busy, receipt);
    pthread_mutex_unlock(&lock);
    return code;
}

static bool app_key(App *app, char *key, size_t size) {

    int n = snprintf(key, size, "%s.%s", app->space, app->name);

    return n > 0 && (size_t)n < size;
}

static bool save_app(json_t *apps, json_t *ops, App *app) {

    Update *u = &app->update;
    json_t *last = json_object_get(ops, u->id);
    const char *tag = app->tag;
    const char *good = app->lastGoodTag;
    char key[512] = {0};
    json_t *row = NULL;

    if (!app_key(app, key, sizeof(key)) || json_object_get(apps, key)) {
        return false;
    }
    if (u->phase == UPDATE_TRIAL || u->phase == UPDATE_ROLLBACK ||
        u->phase == UPDATE_ROLLBACK_FAILED) {
        tag = u->previous;
        good = u->previous;
    }

    row = json_pack("{s:s,s:s,s:s}", "desiredTag", tag,
                    "lastGoodTag", good,
                    "operationId", u->id);
    if (!row || json_object_set_new(apps, key, row)) {
        return false;
    }

    /* A later health snapshot must not reopen an acknowledged operation. */
    if (last && json_is_false(json_object_get(last, "reportPending")) &&
        (matches(last, "phase", "completed") ||
         matches(last, "phase", "rolledBack") ||
         matches(last, "phase", "rollbackFailed") ||
         matches(last, "phase", "failed"))) {
        return true;
    }
    if (u->phase != UPDATE_NONE &&
        json_object_set_new(ops, u->id, update_json(app))) {
        return false;
    }
    return true;
}

bool state_store_save(Config *config, Space *spaceList) {

    App *app = NULL;
    Space *space = NULL;
    json_t *next = NULL;
    json_t *ops = NULL;
    json_t *apps = NULL;
    bool ok = false;

    if (!config || !spaceList) {
        return false;
    }
    pthread_mutex_lock(&lock);
    next = json_deep_copy(saved);
    ops = json_object_get(next, "operations");
    if (!ops || json_object_set_new(next, "apps", json_object())) {
        goto done;
    }

    apps = json_object_get(next, "apps");
    for (space = spaceList; space; space = space->next) {
        for (app = space->appList; app; app = app->next) {
            if (!save_app(apps, ops, app)) {
                goto done;
            }
        }
    }

    ok = persist(next);
    next = NULL;
done:
    json_decref(next);
    pthread_mutex_unlock(&lock);
    return ok;
}

static bool set_tag(char **value, const char *tag) {

    char *copy = NULL;

    if (!tag || (strcmp(tag, "latest") && !installer_valid_tag(tag))) {
        return false;
    }
    copy = strdup(tag);
    if (!copy) {
        return false;
    }

    free(*value);
    *value = copy;
    return true;
}

static bool load_app(App *app, json_t *apps, json_t *ops) {

    char key[512] = {0};
    json_t *row = NULL;
    json_t *record = NULL;
    const char *id = NULL;

    if (!app_key(app, key, sizeof(key))) {
        return false;
    }
    row = json_object_get(apps, key);
    if (!row) {
        return true;
    }

    if (!set_tag(&app->tag, json_string_value(
                     json_object_get(row, "desiredTag"))) ||
        !set_tag(&app->lastGoodTag, json_string_value(
                     json_object_get(row, "lastGoodTag")))) {
        return false;
    }

    id = json_string_value(json_object_get(row, "operationId"));
    if (!id) {
        return !json_object_get(row, "operationId");
    }
    if (!*id) {
        return true;
    }

    record = json_object_get(ops, id);
    if (!matches(record, "space", app->space) ||
        !matches(record, "name", app->name) ||
        !matches(record, "operationId", id) || !update_decode(app, record)) {
        return false;
    }

    if (app->update.phase == UPDATE_ROLLBACK ||
        app->update.phase == UPDATE_ROLLBACK_FAILED) {
        return set_tag(&app->tag, app->update.previous) &&
               set_tag(&app->lastGoodTag, app->update.previous);
    }
    return true;
}

static json_t *read_record(int dir, const char *name, size_t limit) {

    int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = openat(dir, name, flags);
    struct stat st = {0};
    json_t *object = NULL;
    FILE *file = NULL;
    char *data = NULL;

    if (fd < 0) {
        if (dir == directory && errno == ENOENT) {
            return json_pack("{s:{},s:{}}", "apps", "operations");
        }
        return NULL;
    }
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_uid != geteuid() || (st.st_mode & 0022) ||
        st.st_nlink != 1 || (uintmax_t)st.st_size > limit) {
        close(fd);
        return NULL;
    }
    file = fdopen(fd, "r");
    if (!file) {
        close(fd);
        return NULL;
    }

    data = malloc(st.st_size);
    if (data && fread(data, 1, st.st_size, file) == (size_t)st.st_size) {
        object = json_loadb(data, st.st_size, JSON_REJECT_DUPLICATES, NULL);
    }
    free(data);
    fclose(file);
    return object;
}

/* Only healthd confirms a trial. Record that decision locally before
 * contacting the backend, including after an offline normal reboot.
 */
bool state_store_confirm(json_int_t *pending, json_int_t ack) {

    const char *path = getenv("STARTERD_RECOVERY_DIR");
    BootState boot = {0};
    struct stat st = {0};
    char file[48] = {0};
    char temp[56] = {0};
    json_t *record = NULL;
    int dir = -1;
    bool ok = false;

    if (!path || *path != '/' || bootctl_status(&boot) ||
        boot.current != 'A' || boot.mode != BOOT_CONFIRMED ||
        boot.repair > INT64_MAX || (ack && ack != (json_int_t)boot.repair)) {
        return false;
    }
    if (!boot.repair) {
        return true;
    }
    dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) {
        return false;
    }
    if (fstat(dir, &st) || st.st_uid != geteuid() || (st.st_mode & 0022)) {
        goto done;
    }
    snprintf(file, sizeof(file), "repair-%" PRIu64 ".json", boot.repair);
    snprintf(temp, sizeof(temp), ".%s.new", file);
    record = read_record(dir, file, 16384);
    if (!record || !matches(record, "board", boot.board) ||
        !matches(record, "release", boot.release) ||
        json_integer_value(json_object_get(record, "repairId")) !=
        (json_int_t)boot.repair) {
        goto done;
    }
    if (matches(record, "phase", "prepared") ||
        matches(record, "phase", "trial-armed")) {
        if (json_object_set_new(record, "phase", json_string("confirmed")) ||
            json_object_set_new(record, "reportPending", json_true()) ||
            !write_record(dir, file, temp, record)) {
            goto done;
        }
    }
    if (!matches(record, "phase", "confirmed")) {
        goto done;
    }
    if (ack) {
        if (json_object_set_new(record, "reportPending", json_false()) ||
            !write_record(dir, file, temp, record)) {
            goto done;
        }
    }
    *pending = 0;
    if (json_is_true(json_object_get(record, "reportPending"))) {
        *pending = (json_int_t)boot.repair;
    }
    ok = true;

done:
    json_decref(record);
    close(dir);
    return ok;
}

/* The independent receipt on DATA prevents a lost app marker in A
 * from being accepted as a whole-image trial on a provisioned node.
 */
static bool trial_receipt(json_int_t id, const json_t *trial) {

    const char *path = getenv("STARTERD_RECOVERY_DIR");
    char file[48] = {0};
    json_t *record = NULL;
    json_int_t repair = 0;
    struct stat st = {0};
    int dir = -1;
    bool ok = false;

    /* Older images allow manual bootctl trials without a recovery agent. */
    if (!path) {
        return true;
    }
    if (*path != '/' || id <= 0) {
        return false;
    }
    dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) {
        return false;
    }
    snprintf(file, sizeof(file), "repair-%" PRId64 ".json", (int64_t)id);
    if (!fstat(dir, &st) && st.st_uid == geteuid() && !(st.st_mode & 0022)) {
        record = read_record(dir, file, 16384);
    }
    close(dir);

    repair = json_integer_value(json_object_get(record, "repairId"));
    if (repair != id || (!matches(record, "phase", "trial-armed") &&
                         !matches(record, "phase", "prepared"))) {
        goto done;
    }
    if (!trial) {
        ok = matches(record, "kind", "image");
    } else {
        ok = matches(record, "kind", "app") &&
             json_equal(json_object_get(trial, "space"),
                        json_object_get(record, "space")) &&
             json_equal(json_object_get(trial, "app"),
                        json_object_get(record, "app")) &&
             json_equal(json_object_get(trial, "tag"),
                        json_object_get(record, "tag"));
    }

done:
    json_decref(record);
    return ok;
}

bool state_store_trial(Space *spaces, json_int_t id, App **target) {

    json_t *trial = NULL;
    json_int_t repair = 0;
    const char *space = NULL;
    const char *name = NULL;
    const char *tag = NULL;
    App *app = NULL;
    bool ok = false;

    *target = NULL;
    pthread_mutex_lock(&lock);
    trial = json_incref(json_object_get(saved, "recoveryTrial"));
    pthread_mutex_unlock(&lock);
    if (!trial) {
        ok = true;
    } else if (!json_unpack(trial, "{s:I,s:s,s:s,s:s!}",
                            "repairId", &repair, "space", &space,
                            "app", &name, "tag", &tag) && repair == id) {
        app = app_find(spaces, space, name);
        if (app && app->health.enabled && !strcmp(app->tag, tag)) {
            *target = app;
            ok = true;
        }
    }
    ok = ok && trial_receipt(id, trial);
    json_decref(trial);
    return ok;
}

bool state_store_load(Config *config, Space *spaceList) {

    json_t *apps = NULL;
    json_t *ops = NULL;
    json_t *entry = NULL;
    const char *key = NULL;
    Space *space = NULL;
    App *app = NULL;

    if (!config || !spaceList || !open_directory(config->stateDir)) {
        return false;
    }

    saved = read_record(directory, STATE_FILE, MAX_STATE_BYTES);
    apps = json_object_get(saved, "apps");
    if (!json_is_object(apps)) {
        return false;
    }
    ops = json_object_get(saved, "operations");
    if (!ops) {
        ops = json_object();
        if (json_object_set_new(saved, "operations", ops)) {
            return false;
        }
    }
    if (!json_is_object(ops)) {
        return false;
    }

    for (space = spaceList; space; space = space->next) {
        for (app = space->appList; app; app = app->next) {
            if (!load_app(app, apps, ops)) {
                return false;
            }
        }
    }
    /* Also close requests accepted before their worker was dispatched. */
    json_object_foreach(ops, key, entry) {
        if (matches(entry, "phase", "staging")) {
            json_object_set_new(entry, "phase", json_string("failed"));
            json_object_set_new(entry, "result", json_string("failed"));
            json_object_set_new(entry, "reason",
                                json_string("interrupted-staging"));
            json_object_set_new(entry, "reportPending", json_true());
        }
    }

    return state_store_save(config, spaceList);
}
