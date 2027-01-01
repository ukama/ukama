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

static bool equal(const JsonObj *root, const char *key, const char *value) {

    const JsonObj *item = json_object_get(root, key);
    const char *text = json_string_value(item);

    return text && *text && strlen(text) == json_string_length(item) &&
           strcmp(text, value) == 0;
}

static bool bounded(const JsonObj *item, int min, int max, int *out) {

    json_int_t n = json_integer_value(item);

    if (!json_is_integer(item) || n < min || n > max) {
        return false;
    }
    *out = (int)n;
    return true;
}

/* Commissioning is local. A policy PUT cannot repin a switch or its jacks. */
bool site_profile(SwitchdContext *ctx, Site *site) {

    const char *path = getenv("SWITCHD_PROFILE_PATH");
    SiteProfile *p = &site->profile;
    JsonObj *root = NULL;
    JsonObj *names = NULL;
    JsonObj *watts = NULL;
    size_t i = 0;
    size_t j = 0;
    bool ok = false;

    root = json_load_file(path ? path : SITE_PROFILE_PATH,
                          JSON_REJECT_DUPLICATES, NULL);
    if (!root) {
        return false;
    }
    names = json_object_get(root, "if_names");
    watts = json_object_get(root, "start_watts");
    if (!equal(root, "site_id", site->policy.siteId) ||
        !json_is_true(json_object_get(root, "bt_verified")) ||
        !copy_text(p->serial, sizeof(p->serial), json_object_get(root, "serial")) ||
        !copy_text(p->hardware, sizeof(p->hardware), json_object_get(root, "hardware")) ||
        !copy_text(p->firmware, sizeof(p->firmware), json_object_get(root, "firmware")) ||
        json_array_size(names) != SITE_PORTS || json_array_size(watts) != 2 ||
        !bounded(json_array_get(watts, 0), 1, 1000, &p->startWatts[0]) ||
        !bounded(json_array_get(watts, 1), 1, 1000, &p->startWatts[1]) ||
        !bounded(json_object_get(root, "settle_sec"), 1, 120, &p->settleSec) ||
        !bounded(json_object_get(root, "timeout_sec"), p->settleSec + 1,
                 900, &p->timeoutSec)) {
        goto done;
    }

    if (strspn(p->serial, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
               "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(p->serial)) {
        goto done;
    }
    site->emulator = !strcmp(site->policy.siteId, "emu-site");
    if (site->emulator && (strcmp(ctx->config.snmpHost, "127.0.0.1") ||
                           strcmp(p->serial, "EMU-TYCON-0001") ||
                           strcmp(p->hardware, "HW-EMU-1.0") ||
                           strcmp(p->firmware, "SW-EMU-1.0.0"))) {
        goto done;
    }

    for (i = 0; i < SITE_PORTS; i++) {
        if (!copy_text(p->names[i], sizeof(p->names[i]),
                       json_array_get(names, i))) {
            goto done;
        }
        for (j = 0; j < i; j++) {
            if (!strcmp(p->names[i], p->names[j])) {
                goto done;
            }
        }
    }
    ok = true;
done:
    json_decref(root);
    return ok;
}

static bool state_path(const Site *site, char *path) {

    const char *dir = site_dir();
    int n = 0;

    if (dir[0] != '/') {
        return false;
    }
    n = snprintf(path, PATH_MAX, "%s/%s.state.json", dir,
                 site->profile.serial);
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
    if (!state_path(site, path)) {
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
    if (equal(root, "serial", site->profile.serial) &&
        copy_text(s->boot, sizeof(s->boot), json_object_get(root, "boot_id")) &&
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
static bool write_state(const char *path, const JsonObj *root) {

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

    if (!state_path(site, path) || !*meta->bootId || !*meta->instanceId) {
        return false;
    }
    root = json_pack("{s:s,s:s,s:s,s:s,s:s,s:i,s:i,s:I,s:I}",
                     "serial", site->profile.serial, "boot_id", meta->bootId,
                     "instance_id", meta->instanceId, "revision", site->policy.hash,
                     "result", result, "port", (int)port,
                     "holds", (int)site->state.holds,
                     "ticks", (json_int_t)site->ticks,
                     "last_cycle", (json_int_t)site->state.lastCycle);
    if (root) {
        ok = write_state(path, root);
    }
    json_decref(root);
    return ok;
}
