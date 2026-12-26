/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <dirent.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "recovery.h"

static const char *field(json_t *record, const char *name) {

    const char *value = json_string_value(json_object_get(record, name));

    return value ? value : "";
}

static json_t *receipt(int data, const BootState *boot, uint64_t id) {

    char name[48] = {0};
    char node[129] = {0};
    json_t *record = NULL;
    json_int_t repair = 0;

    snprintf(name, sizeof(name), "repair-%" PRIu64 ".json", id);
    record = read_json(data, name, 16384);
    repair = json_integer_value(json_object_get(record, "repairId"));
    if (repair <= 0 || (uint64_t)repair != id ||
        strcmp(field(record, "board"), boot->board) ||
        !read_line(AT_FDCWD, REC_NODE_ID_FILE, node, sizeof(node)) ||
        strcmp(field(record, "nodeId"), node)) {
        json_decref(record);
        return NULL;
    }
    return record;
}

static bool armed(json_t *record, const BootState *boot) {

    const char *phase = field(record, "phase");

    return !strcmp(field(record, "release"), boot->release) &&
           (!strcmp(phase, "prepared") || !strcmp(phase, "trial-armed"));
}

/* Record the failed trial before another job can change bootctl's ID. */
void report_trial(int data, const BootState *boot) {

    char name[48] = {0};
    json_t *record = NULL;

    if (!boot->repair || (strcmp(boot->reason, "trial-failed") &&
                          strcmp(boot->reason, "mount-failed"))) {
        return;
    }
    record = receipt(data, boot, boot->repair);
    snprintf(name, sizeof(name), "repair-%" PRIu64 ".json", boot->repair);
    if (record && armed(record, boot)) {
        if (json_object_set_new(record, "reason", json_string(boot->reason)) ||
            json_object_set_new(record, "phase", json_string("trial-failed")) ||
            json_object_set_new(record, "reportPending", json_true()) ||
            !write_json(data, name, record)) {
            fprintf(stderr, "recovery: cannot record failed trial\n");
        }
    }
    json_decref(record);
}

static bool queued(json_t *record) {

    const char *phase = field(record, "phase");

    if (!json_is_true(json_object_get(record, "reportPending"))) {
        return false;
    }
    return !strcmp(phase, "artifact-unavailable") || !strcmp(phase, "failed") ||
           !strcmp(phase, "trial-failed") || !strcmp(phase, "confirmed");
}

/* Send one report per poll. Rotate even after a rejected receipt so a
 * local repair unknown to the backend cannot starve subsequent reports.
 */
static json_t *next_report(int data, const BootState *boot) {

    static uint64_t cursor = 0;
    int fd = open_dir(data, ".");
    DIR *dir = NULL;
    struct dirent *entry = NULL;
    json_t *record = NULL;
    json_t *best = NULL;
    uint64_t id = 0;
    uint64_t distance = UINT64_MAX;
    uint64_t delta = 0;
    int len = 0;

    if (fd < 0) {
        return NULL;
    }
    dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return NULL;
    }
    while ((entry = readdir(dir))) {
        health_progress();
        len = 0;
        if (sscanf(entry->d_name, "repair-%19" SCNu64 ".json%n", &id,
                   &len) != 1 || !len || entry->d_name[len] || !id) {
            continue;
        }
        delta = id - cursor - 1;
        if (delta > distance) {
            continue;
        }
        record = receipt(data, boot, id);
        if (!queued(record)) {
            json_decref(record);
            continue;
        }
        json_decref(best);
        best = record;
        distance = delta;
    }
    closedir(dir);
    cursor = json_integer_value(json_object_get(best, "repairId"));
    return best;
}

void report_pending(int data, const BootState *boot) {

    char name[48] = {0};
    json_t *record = next_report(data, boot);
    json_t *result = NULL;
    json_t *reply = NULL;
    json_t *ack = NULL;
    json_int_t id = 0;
    const char *phase = NULL;

    if (!record) {
        return;
    }
    id = json_integer_value(json_object_get(record, "repairId"));
    phase = field(record, "phase");
    result = json_pack("{s:I,s:s,s:s}", "repairId", id, "phase", phase,
                       "reason", field(record, "reason"));
    if (result) {
        reply = request_check_in(boot, result);
        ack = json_object_get(reply, "ack");
    }
    if (json_integer_value(json_object_get(ack, "repairId")) == id &&
        !strcmp(field(ack, "phase"), phase)) {
        snprintf(name, sizeof(name), "repair-%" JSON_INTEGER_FORMAT ".json",
                 id);
        if (json_object_set_new(record, "reportPending", json_false()) ||
            !write_json(data, name, record)) {
            fprintf(stderr, "recovery: cannot save acknowledgment\n");
        }
    }
    json_decref(reply);
    json_decref(result);
    json_decref(record);
}
