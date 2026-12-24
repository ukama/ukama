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
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "recovery.h"

/* Never create a replacement DATA directory on the active filesystem. */
static int storage(void) {

    struct stat parent = {0};
    struct stat data = {0};
    struct stat work = {0};
    struct statvfs root = {0};
    int dir = -1;

    if (statvfs(REC_ROOT_DIR, &root) || !(root.f_flag & ST_RDONLY) ||
        stat(REC_DATA_DIR "/..", &parent) || lstat(REC_DATA_DIR, &data) ||
        !S_ISDIR(data.st_mode) || data.st_dev == parent.st_dev ||
        !private_dir(WORK_DIR, &dir)) {
        return -1;
    }
    if (fstat(dir, &work) || data.st_dev != work.st_dev ||
        flock(dir, LOCK_EX | LOCK_NB)) {
        close(dir);
        return -1;
    }
    return dir;
}

/* Match the complete newline-terminated file consumed by bootctl confirm. */
static bool release_matches(int root, const char *release) {

    char bytes[130] = {0};
    struct stat st = {0};
    size_t count = strlen(release);
    int fd = open_file(root, REC_RELEASE_FILE);
    bool ok = false;

    if (fd < 0) {
        return false;
    }
    ok = count < sizeof(bytes) && !fstat(fd, &st) &&
         st.st_size == (off_t)count + 1 && read_bytes(fd, bytes, count + 1) &&
         bytes[count] == '\n' && !memcmp(bytes, release, count);
    close(fd);
    return ok;
}

static bool install(int source, const Repair *job, json_t *record) {

    bool app = !strcmp(job->kind, "app");
    bool ok = false;
    int root = -1;

    if (!app && !target_write(source, job)) {
        return false;
    }

    root = target_mount(app);
    if (root < 0) {
        return false;
    }
    ok = release_matches(root, job->release);
    if (ok && app) {
        ok = repair_app(root, source, job, record);
    }
    if (!target_unmount(root)) {
        return false;
    }
    return ok;
}

/* A new request must never overwrite an earlier operation's receipt. */
static json_t *receipt(const BootState *boot, const Repair *job) {

    json_t *record = json_deep_copy(job->request);

    if (!record) {
        return NULL;
    }
    json_object_del(record, "url");
    if (json_object_set_new(record, "bootId", json_string(boot->bootId)) ||
        json_object_set_new(record, "reason", json_string(boot->reason)) ||
        json_object_set_new(record, "reportPending", json_true())) {
        json_decref(record);
        return NULL;
    }
    return record;
}

static bool record_phase(int data, const char *file, json_t *record,
                         const char *phase) {

    json_t *old = NULL;
    bool same = false;

    if (json_object_set_new(record, "phase", json_string(phase))) {
        return false;
    }
    if (!strcmp(phase, "artifact-unavailable")) {
        old = read_json(data, file, 16384);
        if (old && json_is_false(json_object_get(old, "reportPending"))) {
            json_object_set_new(old, "reportPending", json_true());
        }
        same = old && json_equal(old, record);
        json_decref(old);
    }
    return same || write_json(data, file, record);
}

/* A crash may interrupt a repair. A completed trial consumes the ID in
 * bootctl. A failed installation stays in B until a new action or boot.
 */
static bool can_resume(int data, const char *file, json_t *record,
                       bool remote) {

    json_t *old = read_json(data, file, 16384);
    const char *phase = NULL;
    bool ok = false;

    if (!old) {
        return errno == ENOENT;
    }
    phase = json_string_value(json_object_get(old, "phase"));
    if (!phase || !strcmp(phase, "trial-armed") ||
        !strcmp(phase, "trial-failed") || !strcmp(phase, "confirmed")) {
        goto done;
    }
    if (!strcmp(phase, "failed")) {
        if (remote || json_equal(json_object_get(old, "bootId"),
                                 json_object_get(record, "bootId"))) {
            goto done;
        }
    }
    json_object_set_new(old, "reportPending", json_true());
    /* A prepared short request has its resolved manifest space on disk. */
    if (remote && !strcmp(phase, "prepared") &&
        !json_object_get(record, "space") && json_object_get(old, "space") &&
        json_object_set(record, "space", json_object_get(old, "space"))) {
        goto done;
    }
    json_object_del(old, "phase");
    json_object_set(old, "bootId", json_object_get(record, "bootId"));
    json_object_set(old, "reason", json_object_get(record, "reason"));
    ok = json_equal(old, record);

done:
    json_decref(old);
    return ok;
}

static bool still_in_b(const BootState *before) {

    BootState now = {0};

    return !bootctl_status(&now) && now.current == 'B' &&
           now.mode == BOOT_RECOVERY && now.generation == before->generation &&
           !strcmp(now.bootId, before->bootId);
}

static Result execute(int dir, int data, BootState *boot, const Repair *job) {

    char file[48] = {0};
    BootState check = {0};
    json_t *record = receipt(boot, job);
    Result result = UNAVAILABLE;
    int source = -1;

    snprintf(file, sizeof(file), "repair-%" PRIu64 ".json", job->id);
    if (!record || !can_resume(data, file, record, job->remote)) {
        result = REJECTED;
        goto done;
    }
    source = artifact_open(dir, data, job);
    if (source < 0) {
        if (errno == EBADMSG || errno == EPERM) {
            result = REJECTED;
        }
        record_phase(data, file, record, "artifact-unavailable");
        goto done;
    }
    health_progress();
    if (!still_in_b(boot) || !record_phase(data, file, record, "repairing")) {
        goto done;
    }
    if (!install(source, job, record)) {
        record_phase(data, file, record, "failed");
        result = REPAIR_FAILED;
        goto done;
    }

    /* This durable checkpoint survives a reset immediately after arming. */
    if (!record_phase(data, file, record, "prepared") || !still_in_b(boot) ||
        bootctl_trial(job->release, job->id)) {
        goto done;
    }
    if (bootctl_status(&check) || check.current != 'B' ||
        check.mode != BOOT_ARMED || check.next != 'A' || check.tries != 1 ||
        check.repair != job->id || strcmp(check.release, job->release) ||
        strcmp(check.bootId, boot->bootId)) {
        goto done;
    }
    *boot = check;
    if (!record_phase(data, file, record, "trial-armed")) {
        fprintf(stderr, "recovery: trial armed, receipt still prepared\n");
    }
    result = TRIAL_ARMED;

done:
    if (source >= 0) {
        close(source);
    }
    json_decref(record);
    return result;
}

/* Resume only our own reboot, including a crash after bootctl_trial().
 * A manually armed trial remains under the operator's control.
 */
static bool pending(int data, const BootState *boot) {

    char file[48] = {0};
    json_t *record = NULL;
    json_int_t id = 0;
    const char *phase = NULL;
    const char *board = NULL;
    const char *release = NULL;
    const char *bootId = NULL;
    bool ok = false;

    if (boot->next != 'A' || boot->tries != 1 || !boot->repair) {
        return false;
    }
    snprintf(file, sizeof(file), "repair-%" PRIu64 ".json", boot->repair);
    record = read_json(data, file, 16384);
    if (record && !json_unpack(record, "{s:I,s:s,s:s,s:s,s:s}",
                               "repairId", &id, "bootId", &bootId,
                               "board", &board, "release", &release,
                               "phase", &phase)) {
        ok = id > 0 && (uint64_t)id == boot->repair &&
             !strcmp(bootId, boot->bootId) && !strcmp(board, boot->board) &&
             !strcmp(release, boot->release) &&
             (!strcmp(phase, "prepared") || !strcmp(phase, "trial-armed"));
    }
    json_decref(record);
    return ok;
}

static int request_dir(int data) {

    struct stat st = {0};
    int local = -1;
    int error = 0;

    if (!fstatat(data, "request.json", &st, AT_SYMLINK_NOFOLLOW)) {
        return data;
    }
    if (errno != ENOENT) {
        return -1;
    }
    local = open_dir(AT_FDCWD, REC_LOCAL_DIR);
    if (local >= 0 && fstatat(local, "request.json", &st,
                              AT_SYMLINK_NOFOLLOW)) {
        error = errno;
        close(local);
        errno = error;
        return -1;
    }
    return local;
}

Result repair_step(BootState *boot, uint64_t *id, bool run, bool poll) {

    Repair job = {0};
    Result result = WAITING;
    bool ready = false;
    bool checked = false;
    int data = -1;
    int dir = -1;

    *id = 0;
    if (bootctl_status(boot) || boot->current != 'B') {
        return UNAVAILABLE;
    }
    data = storage();
    if (data < 0) {
        return UNAVAILABLE;
    }
    if (boot->mode == BOOT_ARMED) {
        *id = boot->repair;
        result = pending(data, boot) ? TRIAL_PENDING : UNAVAILABLE;
        close(data);
        return result;
    }
    if (boot->mode != BOOT_RECOVERY || boot->tries || boot->next != 'B') {
        close(data);
        return UNAVAILABLE;
    }
    if (run) {
        report_trial(data, boot);
    }
    dir = request_dir(data);
    if (dir >= 0) {
        ready = request_load(dir, boot, &job);
        if (!ready) {
            json_decref(job.request);
            memset(&job, 0, sizeof(job));
            result = REJECTED;
        }
    } else if (errno != ENOENT) {
        result = UNAVAILABLE;
    }
    if (run && request_remote(data, boot, false, &job)) {
        ready = true;
    }
    /* Give a local or cached repair the first chance, even offline. */
    if (!ready && poll) {
        report_pending(data, boot);
        ready = request_remote(data, boot, true, &job);
        checked = true;
    }
    if (ready) {
        *id = job.id;
        result = execute(job.remote ? data : dir, data, boot, &job);
    }
    if (poll && !checked && result != TRIAL_ARMED) {
        report_pending(data, boot);
        request_remote(data, boot, true, &job);
    }

    json_decref(job.request);
    if (dir >= 0 && dir != data) {
        close(dir);
    }
    close(data);
    return result;
}
