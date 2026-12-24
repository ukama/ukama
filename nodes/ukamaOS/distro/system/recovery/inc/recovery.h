/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <jansson.h>

#include "bootctl.h"
#include "settings.h"

#define WORK_DIR REC_DATA_DIR "/recovery"
#define LIVE_DIR REC_RUN_DIR "/recovery"
#define MOUNT_DIR LIVE_DIR "/primary"

typedef struct {
    const char *board;
    const char *node;
    const char *kind;
    const char *release;
    const char *sha256;
    const char *space;
    const char *app;
    const char *tag;
    const char *url;
    uint64_t id;
    uint64_t size;
    json_t *request;
    bool remote;
} Repair;

int open_dir(int root, const char *path);
int open_file(int root, const char *path);
bool read_line(int root, const char *path, char *value, size_t size);
json_t *read_json(int root, const char *path, size_t limit);
bool write_json(int dir, const char *name, json_t *object);
bool write_all(int fd, const void *data, size_t size);
bool private_dir(const char *path, int *dir);
bool read_bytes(int fd, void *data, size_t size);
void health_progress(void);

bool repair_token(const char *value, size_t max);
json_t *request_check_in(const BootState *boot, json_t *result);
bool request_load(int dir, const BootState *boot, Repair *job);
bool request_remote(int data, const BootState *boot, bool poll, Repair *job);
void report_trial(int data, const BootState *boot);
void report_pending(int data, const BootState *boot);

int artifact_open(int dir, int data, const Repair *job);
bool verify_digest(int fd, const Repair *job);

bool target_write(int source, const Repair *job);
int target_mount(bool writable);
bool target_unmount(int root);
bool app_unpack_package(int source, int destination, const char *sha256);
bool repair_app(int root, int source, const Repair *request, json_t *record);

typedef enum {
    WAITING,
    UNAVAILABLE,
    REJECTED,
    REPAIR_FAILED,
    TRIAL_ARMED,
    TRIAL_PENDING
} Result;

Result repair_step(BootState *boot, uint64_t *id, bool run, bool poll);
