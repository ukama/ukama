/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "recovery.h"

#define STATE_LIMIT (8U << 20)
#define STAGE       ".repair"
#define NEXT_LINK   ".repair-next"
#define DIR_FLAGS   (O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY)

static bool matches(json_t *entry, const char *key, const char *expected) {

    const char *value = json_string_value(json_object_get(entry, key));

    return value && !strcmp(value, expected);
}

/* A repair trial needs a local check in Starter. */
static bool monitored(json_t *entry) {

    json_t *health = json_object_get(entry, "health");
    json_t *enabled = json_object_get(health, "enabled");
    const char *ready = json_string_value(json_object_get(entry, "readiness"));

    if (!health) {
        return ready && !strcasecmp(ready, "yes");
    }
    return json_is_object(health) && (!enabled || json_is_true(enabled));
}

static json_t *named(json_t *items, const char *name) {

    json_t *item = NULL;
    json_t *found = NULL;
    size_t i = 0;

    json_array_foreach(items, i, item) {
        if (!matches(item, "name", name)) {
            continue;
        }
        if (found) {
            return NULL;
        }
        found = item;
    }
    return found;
}

/* A short repair names only an app. Accept one unambiguous space on A. */
static bool select_space(json_t *spaces, json_t *record, Repair *job) {

    json_t *space = NULL;
    json_t *apps = NULL;
    json_t *app = NULL;
    json_t *found = NULL;
    size_t i = 0;
    size_t j = 0;

    job->space = json_string_value(json_object_get(record, "space"));
    if (job->space) {
        return repair_token(job->space, 127);
    }
    json_array_foreach(spaces, i, space) {
        apps = json_object_get(space, "apps");
        if (apps && json_object_get(space, "capps")) {
            return false;
        }
        if (!apps) {
            apps = json_object_get(space, "capps");
        }
        json_array_foreach(apps, j, app) {
            if (!matches(app, "name", job->app)) {
                continue;
            }
            if (found) {
                return false;
            }
            found = space;
        }
    }
    job->space = json_string_value(json_object_get(found, "name"));
    return repair_token(job->space, 127) &&
           !json_object_set(record, "space", json_object_get(found, "name"));
}

/* Resolve the command from A's manifest, never from the download. */
static bool find_command(int root, Repair *job, json_t *record, char *path) {

    json_t *manifest = read_json(root, REC_MANIFEST_FILE, STATE_LIMIT);
    json_t *spaces = json_object_get(manifest, "spaces");
    json_t *space = NULL;
    json_t *apps = NULL;
    json_t *legacy = NULL;
    json_t *entry = NULL;
    const char *cmd = NULL;
    bool ok = false;

    if (!select_space(spaces, record, job)) {
        json_decref(manifest);
        return false;
    }
    space = named(spaces, job->space);
    apps = json_object_get(space, "apps");
    legacy = json_object_get(space, "capps");
    entry = named(apps ? apps : legacy, job->app);
    cmd = json_string_value(json_object_get(entry, "cmd"));

    if (!(apps && legacy) && monitored(entry) &&
        !matches(entry, "service", "starter") &&
        cmd && *cmd && *cmd != '/' && strlen(cmd) < PATH_MAX - 1) {
        path[0] = '/';
        strcpy(path + 1, cmd);
        ok = true;
    }
    json_decref(manifest);
    return ok;
}

/* Detach superseded work without dropping an unreported receipt. */
static bool close_pending(json_t *ops, const Repair *job) {

    const char *key = NULL;
    json_t *op = NULL;

    json_object_foreach(ops, key, op) {
        if (!matches(op, "space", job->space) ||
            !matches(op, "name", job->app)) {
            continue;
        }
        if (!matches(op, "phase", "staging") &&
            !matches(op, "phase", "trial") &&
            !matches(op, "phase", "observing") &&
            !matches(op, "phase", "rollback")) {
            continue;
        }
        if (json_object_set_new(op, "phase", json_string("failed")) ||
            json_object_set_new(op, "result", json_string("failed")) ||
            json_object_set_new(op, "reason", json_string("offline-repair")) ||
            json_object_set_new(op, "committed", json_false()) ||
            json_object_set_new(op, "activeTag", json_string("")) ||
            json_object_set_new(op, "reportPending", json_true())) {
            return false;
        }
    }
    return true;
}

/* Starter restores these tags before it examines the current symlink. */
static json_t *prepare_state(int dir, const Repair *job) {

    char key[512] = {0};
    struct stat st = {0};
    json_t *state = NULL;
    json_t *apps = NULL;
    json_t *ops = NULL;
    json_t *row = NULL;
    json_t *trial = NULL;
    char *data = NULL;
    int n = 0;

    n = snprintf(key, sizeof(key), "%s.%s", job->space, job->app);
    if (n <= 0 || (size_t)n >= sizeof(key)) {
        return NULL;
    }

    /* Starter refuses state directories writable by other users. */
    if (fstat(dir, &st) || st.st_uid != geteuid() || (st.st_mode & 0022)) {
        return NULL;
    }
    if (!fstatat(dir, "state.json", &st, AT_SYMLINK_NOFOLLOW)) {
        state = read_json(dir, "/state.json", STATE_LIMIT);
    } else if (errno == ENOENT) {
        state = json_pack("{s:{},s:{}}", "apps", "operations");
    }
    apps = json_object_get(state, "apps");
    ops = json_object_get(state, "operations");
    if (!json_is_object(apps) || (ops && !json_is_object(ops)) ||
        (ops && !close_pending(ops, job))) {
        goto fail;
    }

    row = json_pack("{s:s,s:s,s:s}", "desiredTag", job->tag,
                    "lastGoodTag", job->tag, "operationId", "");
    if (!row || json_object_set_new(apps, key, row)) {
        goto fail;
    }
    /* Keep the expected running release for Starter's trial check. */
    trial = json_pack("{s:I,s:s,s:s,s:s}", "repairId", (json_int_t)job->id,
                      "space", job->space, "app", job->app, "tag", job->tag);
    if (!trial || json_object_set_new(state, "recoveryTrial", trial)) {
        goto fail;
    }
    data = json_dumps(state, JSON_COMPACT);
    if (!data || strlen(data) > STATE_LIMIT) {
        free(data);
        goto fail;
    }
    free(data);
    return state;

fail:
    json_decref(state);
    return NULL;
}

static int app_dir(int root, const Repair *job) {

    const char *parts[] = {job->space, job->app};
    int dir = open_dir(root, REC_APPS_DIR);
    int child = -1;
    unsigned i = 0;

    for (i = 0; dir >= 0 && i < 2; i++) {
        if ((mkdirat(dir, parts[i], 0755) && errno != EEXIST) || fsync(dir)) {
            close(dir);
            return -1;
        }
        child = openat(dir, parts[i], DIR_FLAGS);
        close(dir);
        dir = child;
    }
    return dir;
}

static DIR *listing(int parent, const char *name) {

    int fd = openat(parent, name, DIR_FLAGS);
    DIR *dir = NULL;

    if (fd >= 0) {
        dir = fdopendir(fd);
        if (!dir) {
            close(fd);
        }
    }
    return dir;
}

static struct dirent *next_member(DIR *dir) {

    struct dirent *entry = NULL;

    errno = 0;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
            break;
        }
    }
    return entry;
}

/* Remove only our own interrupted staging tree, without following links. */
static bool discard(int parent, const char *name, unsigned depth) {

    struct dirent *entry = NULL;
    DIR *dir = NULL;
    int fd = -1;
    bool ok = false;

    if (!depth) {
        return false;
    }
    dir = listing(parent, name);
    if (!dir) {
        return errno == ENOENT;
    }
    fd = dirfd(dir);
    while ((entry = next_member(dir))) {
        if (unlinkat(fd, entry->d_name, 0) &&
            !discard(fd, entry->d_name, depth - 1)) {
            goto done;
        }
    }
    ok = !errno && !unlinkat(parent, name, AT_REMOVEDIR);

done:
    closedir(dir);
    return ok;
}

/* The builder packs either a flat release or one name_VERSION directory. */
static bool layout(int stage, const Repair *job, char *wrapper) {

    struct dirent *entry = NULL;
    DIR *dir = NULL;
    struct stat st = {0};
    bool ok = false;
    int n = 0;

    n = snprintf(wrapper, NAME_MAX + 1, "%s_%s", job->app, job->tag);
    if (n <= 0 || n > NAME_MAX) {
        return false;
    }
    if (!fstatat(stage, "VERSION", &st, AT_SYMLINK_NOFOLLOW)) {
        if (!fstatat(stage, wrapper, &st, AT_SYMLINK_NOFOLLOW)) {
            return false;
        }
        wrapper[0] = '\0';
        return errno == ENOENT;
    }
    dir = listing(stage, ".");
    if (!dir) {
        return false;
    }
    entry = next_member(dir);
    ok = entry && !strcmp(entry->d_name, wrapper) &&
         !next_member(dir) && !errno;
    closedir(dir);
    return ok;
}

static bool validate(int release, const Repair *job, const char *cmd) {

    struct stat st = {0};
    char version[132] = {0};
    int fd = -1;
    bool ok = false;

    if (!read_line(release, "/VERSION", version, sizeof(version)) ||
        strcmp(version, job->tag)) {
        return false;
    }
    fd = open_file(release, cmd);
    if (fd < 0) {
        return false;
    }
    ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
         (st.st_mode & 0111) && !(st.st_mode & 06000);
    close(fd);
    return ok && !fchmod(release, 0755) && !fsync(release);
}

static bool publish(int dir, int stage, const Repair *job, const char *cmd) {

    char wrapper[NAME_MAX + 1] = {0};
    struct stat st = {0};
    const char *name = NULL;
    int parent = -1;
    int release = -1;
    unsigned flags = RENAME_NOREPLACE;
    bool ok = false;

    if (!layout(stage, job, wrapper)) {
        return false;
    }
    parent = *wrapper ? stage : dir;
    name = *wrapper ? wrapper : STAGE;
    release = openat(parent, name, DIR_FLAGS);
    if (release < 0) {
        return false;
    }
    ok = validate(release, job, cmd);
    close(release);
    if (!ok) {
        return false;
    }

    /* An installed copy of the same version may itself be damaged. */
    if (!fstatat(dir, job->tag, &st, AT_SYMLINK_NOFOLLOW)) {
        if (!S_ISDIR(st.st_mode)) {
            return false;
        }
        flags = RENAME_EXCHANGE;
    } else if (errno != ENOENT) {
        return false;
    }
    if (!fstatat(dir, "current", &st, AT_SYMLINK_NOFOLLOW)) {
        if (!S_ISLNK(st.st_mode)) {
            return false;
        }
    } else if (errno != ENOENT) {
        return false;
    }
    if (syscall(SYS_renameat2, parent, name, dir, job->tag, flags) ||
        fsync(parent) || fsync(dir)) {
        return false;
    }

    if (unlinkat(dir, NEXT_LINK, 0) && errno != ENOENT) {
        return false;
    }
    return !symlinkat(job->tag, dir, NEXT_LINK) &&
           !renameat(dir, NEXT_LINK, dir, "current") && !fsync(dir);
}

bool repair_app(int root, int source, const Repair *request, json_t *record) {

    Repair target = *request;
    Repair *job = &target;
    char cmd[PATH_MAX] = {0};
    json_t *state = NULL;
    int stateDir = -1;
    int dir = -1;
    int stage = -1;
    bool ok = false;

    if (!strcmp(job->app, "starter") || !strcmp(job->app, "starterd") ||
        !strcmp(job->app, "starter.d") ||
        !find_command(root, job, record, cmd)) {
        return false;
    }
    stateDir = open_dir(root, REC_STATE_DIR);
    if (stateDir < 0) {
        return false;
    }
    state = prepare_state(stateDir, job);
    if (!state) {
        close(stateDir);
        return false;
    }
    dir = app_dir(root, job);
    if (dir < 0 || !discard(dir, STAGE, 34) || mkdirat(dir, STAGE, 0700)) {
        goto done;
    }
    stage = openat(dir, STAGE, DIR_FLAGS);
    ok = stage >= 0 && app_unpack_package(source, stage, job->sha256) &&
         publish(dir, stage, job, cmd) &&
         write_json(stateDir, "state.json", state);

done:
    if (stage >= 0) {
        close(stage);
        discard(dir, STAGE, 34);
    }
    if (dir >= 0) {
        close(dir);
    }
    close(stateDir);
    json_decref(state);
    return ok;
}
