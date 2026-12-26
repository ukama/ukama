/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <string.h>

#include "backend.h"
#include "recovery.h"

#define REQUEST_LIMIT 8192
#define APP_LIMIT     (512ULL << 20)

bool repair_token(const char *value, size_t max) {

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
    if (!repair_token(job->release, 128) || strlen(job->sha256) != 64 ||
        strspn(job->sha256, "0123456789abcdef") != 64) {
        return false;
    }
    if ((job->remote || job->url) && !backend_artifact_url(job->url)) {
        return false;
    }

    if (!strcmp(job->kind, "image")) {
        return !job->app && !job->space && !job->tag;
    }

    return !strcmp(job->kind, "app") && job->size <= APP_LIMIT &&
           !strcmp(job->release, boot->release) &&
           repair_token(job->app, 127) &&
           ((job->remote && !job->space) || repair_token(job->space, 127)) &&
           repair_token(job->tag, 127) && strcasecmp(job->tag, "latest") &&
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

/* A short reply is scoped to this node. Bind it before caching, and keep
 * any explicit fields for the same checks as a local repair request.
 */
static bool bind_request(json_t *reply, const BootState *boot,
                         const char *node) {

    const char *kind = json_string_value(json_object_get(reply, "kind"));

    if (!kind) {
        return false;
    }
    if (!json_object_get(reply, "nodeId") &&
        json_object_set_new(reply, "nodeId", json_string(node))) {
        return false;
    }
    if (!json_object_get(reply, "board") &&
        json_object_set_new(reply, "board", json_string(boot->board))) {
        return false;
    }
    if (!strcmp(kind, "app") && !json_object_get(reply, "release") &&
        json_object_set_new(reply, "release", json_string(boot->release))) {
        return false;
    }
    return true;
}

json_t *request_check_in(const BootState *boot, json_t *result) {

    char node[129] = {0};
    json_t *body = NULL;
    json_t *reply = NULL;

    if (!read_line(AT_FDCWD, REC_NODE_ID_FILE, node, sizeof(node)) ||
        boot->repair > INT64_MAX) {
        return NULL;
    }
    body = json_pack("{s:s,s:s,s:s,s:s,s:I}", "board", boot->board,
                     "mode", "recovery", "reason", boot->reason,
                     "release", boot->release,
                     "lastRepairId", (json_int_t)boot->repair);
    if (body && (!result || !json_object_set(body, "result", result))) {
        health_progress();
        reply = backend_check_in(node, body);
        health_progress();
    }
    json_decref(body);
    if (reply && !result && !bind_request(reply, boot, node)) {
        json_decref(reply);
        return NULL;
    }
    return reply;
}

/* Never replace a durable command with an empty or older response. */
bool request_remote(int data, const BootState *boot, bool poll, Repair *job) {

    Repair next = {.remote = true};

    if (poll) {
        next.request = request_check_in(boot, NULL);
    } else {
        next.request = read_json(data, "remote.json", REQUEST_LIMIT);
    }
    if (!verify(boot, &next) || next.id <= job->id ||
        (poll && !write_json(data, "remote.json", next.request))) {
        json_decref(next.request);
        return false;
    }
    json_decref(job->request);
    *job = next;
    return true;
}
