/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "backend.h"
#include "recovery.h"

#define REQUEST_LIMIT 8192
#define APP_LIMIT     (512ULL << 20)

static bool token(const char *value, size_t max) {

    const char *allowed = "0123456789abcdefghijklmnopqrstuvwxyz"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ._+-";

    return value && *value && *value != '.' && *value != '-' &&
           strlen(value) <= max && strspn(value, allowed) == strlen(value);
}

static bool matches(const Repair *job, const BootState *boot) {

    char node[129] = {0};

    if (!read_line(AT_FDCWD, REC_NODE_ID_FILE, node, sizeof(node)) ||
        !*node || strcmp(node, job->node) || strcmp(boot->board, job->board)) {
        return false;
    }
    if (!token(job->release, 128) || strlen(job->sha256) != 64 ||
        strspn(job->sha256, "0123456789abcdef") != 64) {
        return false;
    }
    if (job->url && !backend_artifact_url(job->url, job->sha256)) {
        return false;
    }

    if (!strcmp(job->kind, "image")) {
        return !job->app && !job->space && !job->tag;
    }

    return !strcmp(job->kind, "app") && job->size <= APP_LIMIT &&
           !strcmp(job->release, boot->release) &&
           token(job->app, 127) && token(job->space, 127) &&
           token(job->tag, 127) && strcasecmp(job->tag, "latest") &&
           strcasecmp(job->tag, "current");
}

static bool decode(json_t *object, const BootState *boot, Repair *job) {

    json_int_t id = 0;
    json_int_t bytes = 0;

    if (json_unpack(object, "{s:s,s:s,s:I,s:s,s:s,s:I,s:s,"
                    "s?:s,s?:s,s?:s,s?:s!}",
                    "board", &job->board, "nodeId", &job->node,
                    "repairId", &id, "kind", &job->kind,
                    "sha256", &job->sha256, "size", &bytes,
                    "release", &job->release, "space", &job->space,
                    "app", &job->app, "tag", &job->tag, "url", &job->url)) {
        return false;
    }

    /* Starter carries the trial ID in a signed 64-bit JSON integer. */
    if (id <= 0 || bytes <= 0) {
        return false;
    }
    job->id = id;
    job->size = bytes;
    return matches(job, boot);
}

static bool verify(const BootState *boot, Repair *job) {

    if (!job->request || !decode(job->request, boot, job)) {
        errno = EINVAL;
        return false;
    }
    if (job->id <= boot->repair) {
        errno = ESTALE;
        return false;
    }
    return true;
}

bool request_load(int dir, const BootState *boot, Repair *job) {

    job->request = read_json(dir, "request.json", REQUEST_LIMIT);
    return verify(boot, job);
}

static bool download_job(int data, const BootState *boot, Repair *job) {

    char path[128] = {0};
    BackendReply reply = {0};
    Repair next = {0};
    int status = 0;
    int n = 0;

    n = snprintf(path, sizeof(path), "/v1/repairs/next?board=%s&after=%"
                 PRIu64, boot->board, boot->repair);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }

    health_progress();
    status = backend_call(path, NULL, &reply);
    health_progress();
    if (status != 200 || !reply.size || reply.size > REQUEST_LIMIT ||
        strlen(reply.data) != reply.size) {
        return false;
    }

    next.request = json_loadb(reply.data, reply.size,
                              JSON_REJECT_DUPLICATES, NULL);
    if (!verify(boot, &next) || next.id <= job->id ||
        !write_json(data, "remote.json", next.request)) {
        json_decref(next.request);
        return false;
    }
    json_decref(job->request);
    *job = next;
    job->remote = true;
    return true;
}

/* A new remote command can supersede a failed local repair. After an
 * interruption, a cached command must pass every check again.
 */
bool request_remote(int data, const BootState *boot, bool poll, Repair *job) {

    Repair saved = {0};

    saved.request = read_json(data, "remote.json", REQUEST_LIMIT);
    if (saved.request && verify(boot, &saved) && saved.id > job->id) {
        json_decref(job->request);
        *job = saved;
        job->remote = true;
    } else {
        json_decref(saved.request);
    }
    if (poll) {
        download_job(data, boot, job);
    }
    return job->remote;
}
