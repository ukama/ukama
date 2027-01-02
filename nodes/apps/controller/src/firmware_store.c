/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <openssl/crypto.h>

#include "firmware_store.h"

static const char *const phases[] = {
    "idle", "preparing", "prepared", "applying", "verifying",
    "done", "failed", "review"
};

const char *firmware_phase(FirmwarePhase phase) {

    return phases[phase];
}

static int private_file(int dir, const char *name, size_t limit) {

    struct stat info = {0};
    int fd = -1;

    if (dir < 0) {
        return -1;
    }

    fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_uid != geteuid() || (info.st_mode & 0077) ||
        info.st_size <= 0 || (size_t)info.st_size > limit) {
        close(fd);
        return -1;
    }

    return fd;
}

static json_t *read_record(int dir, const char *name) {

    json_t *record = NULL;
    int fd = private_file(dir, name, 8192);

    if (fd >= 0) {
        record = json_loadfd(fd, JSON_REJECT_DUPLICATES, NULL);
        close(fd);
    }

    return record;
}

int firmware_store_open(void) {

    struct stat info = {0};
    int dir = open(FW_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

    if (dir < 0) {
        return -1;
    }
    if (fstat(dir, &info) || info.st_uid != geteuid() ||
        (info.st_mode & 0077) || flock(dir, LOCK_EX | LOCK_NB)) {
        close(dir);
        errno = EACCES;
        return -1;
    }

    return dir;
}

json_t *firmware_job_json(const FirmwareJob *job) {

    return json_pack("{s:s,s:I,s:I,s:I,s:I,s:s,s:s,s:s,s:s,s:s,"
                     "s:s,s:s,s:s,s:s,s:b,s:b,s:b}",
                     "phase", firmware_phase(job->phase),
                     "job_id", job->id, "connection_id", job->connection,
                     "deadline", job->deadline, "updated", job->updated,
                     "pid", job->pid, "serial", job->serial,
                     "from_version", job->before, "target_version", job->target,
                     "observed_version", job->observed, "manifest_sha256", job->digest,
                     "image_sha256", job->imageHash, "updater_sha256", job->toolHash,
                     "reason", job->reason, "version_verified", job->versionVerified,
                     "settings_verified", job->settingsVerified,
                     "owner_unknown", job->ownerUnknown);
}

static bool copy_text(json_t *record, const char *name, char *out, size_t size) {

    json_t *field = json_object_get(record, name);
    const char *value = json_string_value(field);
    size_t length = json_string_length(field);

    if (!value || length >= size || strlen(value) != length) {
        return false;
    }
    memcpy(out, value, length + 1);
    return true;
}

static bool valid_digest(const char *digest) {

    return strlen(digest) == 64 &&
           strspn(digest, "0123456789abcdef") == 64;
}

static bool decode_job(json_t *record, FirmwareJob *job) {

    const char *phase = NULL;
    int version = 0;
    int settings = 0;
    int owner = 0;
    int i = 0;

    /* Enrollment is deliberate. Never treat a lost journal as first use. */
    if (json_object_size(record) == 1 &&
        json_is_true(json_object_get(record, "enroll"))) {
        return true;
    }

    if (json_object_size(record) != 17 ||
        json_unpack(record, "{s:s,s:I,s:I,s:I,s:I,s:b,s:b,s:b}",
                    "phase", &phase, "job_id", &job->id,
                    "connection_id", &job->connection, "deadline", &job->deadline,
                    "updated", &job->updated, "version_verified", &version,
                    "settings_verified", &settings, "owner_unknown", &owner)) {
        return false;
    }

    for (i = FW_IDLE; i <= FW_REVIEW; i++) {
        if (!strcmp(phase, phases[i])) {
            break;
        }
    }
    if (i > FW_REVIEW || job->id < 0 || (i != FW_IDLE && !job->id && i != FW_REVIEW) ||
        job->connection < 0 || job->updated <= 0 || job->deadline < 0 ||
        (i == FW_APPLYING && !owner) ||
        (owner && i != FW_APPLYING && i != FW_REVIEW) || (settings && !version) ||
        (i == FW_DONE && !settings)) {
        return false;
    }

    job->phase = (FirmwarePhase)i;
    job->versionVerified = version;
    job->settingsVerified = settings;
    job->ownerUnknown = owner;

    return copy_text(record, "pid", job->pid, sizeof(job->pid)) &&
           copy_text(record, "serial", job->serial, sizeof(job->serial)) &&
           copy_text(record, "from_version", job->before, sizeof(job->before)) &&
           copy_text(record, "target_version", job->target, sizeof(job->target)) &&
           copy_text(record, "observed_version", job->observed, sizeof(job->observed)) &&
           copy_text(record, "manifest_sha256", job->digest, sizeof(job->digest)) &&
           copy_text(record, "image_sha256", job->imageHash, sizeof(job->imageHash)) &&
           copy_text(record, "updater_sha256", job->toolHash, sizeof(job->toolHash)) &&
           copy_text(record, "reason", job->reason, sizeof(job->reason)) &&
           job->pid[0] && job->serial[0] && job->before[0] &&
           (job->phase != FW_DONE || !strcmp(job->target, job->observed)) &&
           (!job->id || (job->target[0] && valid_digest(job->digest) &&
            valid_digest(job->imageHash) && valid_digest(job->toolHash)));
}

bool firmware_store_load(int dir, FirmwareJob *job) {

    json_t *record = read_record(dir, "journal.json");
    FirmwareJob saved = {0};
    bool ok = record && decode_job(record, &saved);

    json_decref(record);
    if (ok) {
        *job = saved;
    }
    return ok;
}

bool firmware_store_save(int dir, const FirmwareJob *job) {

    json_t *record = NULL;
    int fd = private_file(dir, "journal.json", 8192);
    bool ok = false;

    if (fd < 0) {
        return false;
    }
    close(fd);

    record = firmware_job_json(job);
    if (!record) {
        return false;
    }

    unlinkat(dir, "journal.tmp", 0);
    fd = openat(dir, "journal.tmp", O_WRONLY | O_CREAT | O_EXCL |
                O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ok = json_dumpfd(record, fd, JSON_COMPACT) == 0 && fsync(fd) == 0;
        if (close(fd) != 0) {
            ok = false;
        }
    }
    json_decref(record);

    if (!ok || renameat(dir, "journal.tmp", dir, "journal.json")) {
        unlinkat(dir, "journal.tmp", 0);
        return false;
    }

    return fsync(dir) == 0;
}

bool firmware_authenticated(int dir, const char *authorization) {

    char token[66] = {0};
    ssize_t count = 0;
    int fd = -1;
    bool valid = false;

    if (!authorization || strncmp(authorization, "Bearer ", 7) ||
        strlen(authorization + 7) != 64) {
        return false;
    }

    fd = private_file(dir, "local.token", 65);
    if (fd < 0) {
        return false;
    }
    count = read(fd, token, sizeof(token));
    close(fd);
    valid = (count == 64 || (count == 65 && token[64] == '\n')) &&
            strspn(token, "0123456789abcdef") == 64 &&
            !CRYPTO_memcmp(authorization + 7, token, 64);
    OPENSSL_cleanse(token, sizeof(token));

    return valid;
}

/* Operator evidence is out of band. The HTTP caller cannot set these flags. */
bool firmware_permitted(int dir, const FirmwareJob *job, bool consume) {

    const char *const checks[] = {
        "stable_power", "settings_saved", "charging_inhibited",
        "local_recovery", "site_frozen", "persistent_storage", "port_qualified"
    };
    json_t *record = read_record(dir, "permit.json");
    json_int_t id = 0;
    json_int_t expires = 0;
    const char *serial = NULL;
    const char *digest = NULL;
    time_t now = time(NULL);
    size_t i = 0;
    bool ok = false;

    if (json_object_size(record) != 11 ||
        json_unpack(record, "{s:I,s:I,s:s,s:s}", "job_id", &id,
                    "expires_at", &expires, "serial", &serial,
                    "manifest_sha256", &digest) ||
        id != job->id || strcmp(serial, job->serial) || strcmp(digest, job->digest) ||
        now <= 0 || expires <= now || expires > now + 900) {
        goto done;
    }

    for (i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
        if (!json_is_true(json_object_get(record, checks[i]))) {
            goto done;
        }
    }

    ok = !consume || (unlinkat(dir, "permit.json", 0) == 0 && fsync(dir) == 0);

done:
    json_decref(record);
    return ok;
}

int firmware_site_lock(void) {

    struct stat info = {0};
    int fd = open(FW_SITE_LOCK, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);

    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_uid != geteuid() || (info.st_mode & 0077) ||
        flock(fd, LOCK_EX | LOCK_NB)) {
        close(fd);
        return -1;
    }
    return fd;
}
