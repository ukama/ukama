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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "site.h"
#include "utils.h"

const char *site_dir(void) {

    const char *dir = getenv("SWITCHD_DATA_DIR");

    return dir ? dir : SITE_DATA_PATH;
}

static bool copy_text(char *dst, size_t size, const JsonObj *item) {

    const char *value = json_string_value(item);

    if (!value || !*value || strlen(value) >= size ||
        strlen(value) != json_string_length(item)) {
        return false;
    }
    snprintf(dst, size, "%s", value);
    return true;
}

static bool bounded(const JsonObj *item, int min, int max, int *out) {

    json_int_t n = json_integer_value(item);

    if (!json_is_integer(item) || n < min || n > max) {
        return false;
    }
    *out = (int)n;
    return true;
}

static bool state_path(char *path) {

    const char *dir = site_dir();
    int n = 0;

    if (dir[0] != '/') {
        return false;
    }
    n = snprintf(path, PATH_MAX, "%s/state.json", dir);
    return n > 0 && n < PATH_MAX;
}

bool site_load(Site *site) {

    SiteState *s = &site->state;
    char path[PATH_MAX] = {0};
    JsonObj *root = NULL;
    json_int_t ticks = 0;
    json_int_t last = 0;
    int holds = 0;
    int port = 0;
    int fd = -1;
    bool ok = false;

    *s = (SiteState){0};
    if (!state_path(path)) {
        return false;
    }
    fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return errno == ENOENT;
    }
    root = json_loadfd(fd, JSON_REJECT_DUPLICATES, NULL);
    close(fd);
    if (!root) {
        return false;
    }
    if (copy_text(s->boot, sizeof(s->boot), json_object_get(root, "boot_id")) &&
        copy_text(s->instance, sizeof(s->instance),
                  json_object_get(root, "instance_id")) &&
        copy_text(s->revision, sizeof(s->revision), json_object_get(root, "revision")) &&
        copy_text(s->result, sizeof(s->result), json_object_get(root, "result")) &&
        bounded(json_object_get(root, "port"), 0, SITE_PORTS, &port) &&
        bounded(json_object_get(root, "holds"), 0, 3, &holds) &&
        json_unpack(root, "{s:I,s:I}", "ticks", &ticks, "last_cycle", &last) == 0 &&
        ticks >= 0 && ticks <= UINT32_MAX && last >= 0) {
        s->port = (uint32_t)port;
        s->ticks = (uint32_t)ticks;
        s->lastCycle = last;
        s->holds = (uint32_t)holds;
        s->exists = true;
        ok = true;
    }
    json_decref(root);
    return ok;
}

/* A failed intent commit prevents the SET. A crash after committing intent
 * leaves an explicit uncertain outcome that startup cannot replay. */
bool site_write(const char *path, const JsonObj *root) {

    char tmp[PATH_MAX] = {0};
    int fd = -1;
    int dirFd = -1;
    int len = 0;
    bool ok = false;

    len = snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
    if (len <= 0 || (size_t)len >= sizeof(tmp) ||
        mkdir_p(site_dir(), 0700) != 0) {
        return false;
    }
    dirFd = open(site_dir(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd < 0) {
        return false;
    }
    fd = mkstemp(tmp);
    if (fd >= 0) {
        ok = json_dumpfd(root, fd, JSON_COMPACT) == 0 && fsync(fd) == 0;
        ok = close(fd) == 0 && ok;
        ok = ok && rename(tmp, path) == 0 && fsync(dirFd) == 0;
        if (!ok) {
            unlink(tmp);
        }
    }
    close(dirFd);
    return ok;
}

bool site_store(const SwitchdContext *ctx, Site *site, const char *result,
                uint32_t port) {

    char path[PATH_MAX] = {0};
    const SwitchSnapshot *meta = &ctx->snapshot;
    JsonObj *root = NULL;
    bool ok = false;

    if (!state_path(path) || !*meta->bootId || !*meta->instanceId) {
        return false;
    }
    root = json_pack("{s:s,s:s,s:s,s:s,s:i,s:i,s:I,s:I}",
                     "boot_id", meta->bootId,
                     "instance_id", meta->instanceId, "revision", site->policy.hash,
                     "result", result, "port", (int)port,
                     "holds", (int)site->state.holds,
                     "ticks", (json_int_t)site->ticks,
                     "last_cycle", (json_int_t)site->state.lastCycle);
    if (root) {
        ok = site_write(path, root);
    }
    json_decref(root);
    return ok;
}
