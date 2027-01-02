/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "firmware_store.h"

#if CONTROLLER_VENDOR_TEST != 1
#error "Firmware store tests require CONTROLLER_VENDOR_TEST"
#endif

#define HASH "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define JOURNAL FW_DIR "/journal.json"
#define TOKEN FW_DIR "/local.token"
#define PERMIT FW_DIR "/permit.json"

static void check(bool ok, const char *name) {

    if (!ok) {
        fprintf(stderr, "FAIL  %s\n", name);
        exit(1);
    }
    printf("PASS  %s\n", name);
}

static void put_file(const char *path, const char *text) {

    size_t length = strlen(text);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);

    if (fd < 0 || write(fd, text, length) != (ssize_t)length || close(fd)) {
        perror(path);
        exit(1);
    }
}

static void permits(int dir, const FirmwareJob *job) {

    char text[512] = {0};
    const char *format =
        "{\"job_id\":%d,\"serial\":\"TEST-42\",\"manifest_sha256\":\"" HASH
        "\",\"expires_at\":%ld,\"stable_power\":true,\"settings_saved\":true,"
        "\"charging_inhibited\":%s,\"local_recovery\":true,\"site_frozen\":true,"
        "\"persistent_storage\":true,\"port_qualified\":true}";
    long now = (long)time(NULL);

    snprintf(text, sizeof(text), format, 7, now - 1, "true");
    put_file(PERMIT, text);
    check(!firmware_permitted(dir, job, true), "Expired permit rejected");
    snprintf(text, sizeof(text), format, 7, now + 1200, "true");
    put_file(PERMIT, text);
    check(!firmware_permitted(dir, job, true), "Long-lived permit rejected");
    snprintf(text, sizeof(text), format, 8, now + 300, "true");
    put_file(PERMIT, text);
    check(!firmware_permitted(dir, job, true), "Permit bound to another job");
    snprintf(text, sizeof(text), format, 7, now + 300, "false");
    put_file(PERMIT, text);
    check(!firmware_permitted(dir, job, true), "Missing charging hold blocks apply");
    snprintf(text, sizeof(text), format, 7, now + 300, "true");
    put_file(PERMIT, text);
    check(firmware_permitted(dir, job, false) && firmware_permitted(dir, job, true) &&
          !firmware_permitted(dir, job, true), "Permit inspected then consumed once");
}

int main(void) {

    FirmwareJob job = {
        .phase = FW_APPLYING, .id = 7, .connection = 3, .deadline = 200,
        .updated = 100, .pid = "0xA073", .serial = "TEST-42", .before = "166",
        .target = "167", .digest = HASH, .imageHash = HASH, .toolHash = HASH,
        .reason = "applying", .ownerUnknown = true
    };
    FirmwareJob saved = {0};
    char workDir[] = "store.XXXXXX";
    char badToken[] = "Bearer " HASH;
    int dir = -1;
    int lock = -1;

    umask(0077);
    if (!mkdtemp(workDir) || chdir(workDir)) {
        return 1;
    }
    check(firmware_store_open() < 0 && firmware_site_lock() < 0,
          "No implicit storage or maintenance lock");
    check(!symlink(".", FW_DIR) && firmware_store_open() < 0 && !unlink(FW_DIR),
          "Symlinked store rejected");
    check(!mkdir(FW_DIR, 0700) && !chmod(FW_DIR, 0755) &&
          firmware_store_open() < 0 && !chmod(FW_DIR, 0700), "Private store required");
    dir = firmware_store_open();
    check(dir >= 0 && firmware_store_open() < 0, "Only one journal owner");
    check(!firmware_store_load(dir, &saved) && !firmware_store_save(dir, &job),
          "Lost journal cannot silently enroll");
    put_file(JOURNAL, "{\"enroll\":true}");
    check(firmware_store_load(dir, &saved) && saved.phase == FW_IDLE &&
          firmware_store_save(dir, &job), "Explicit enrollment and durable intent");
    close(dir);
    dir = firmware_store_open();
    check(firmware_store_load(dir, &saved) && saved.phase == FW_APPLYING &&
          saved.ownerUnknown && saved.id == job.id && saved.connection == 3 &&
          saved.deadline == 200 && !strcmp(saved.serial, job.serial) &&
          !strcmp(saved.digest, job.digest), "Applying state survives reopen");

    job.phase = FW_DONE;
    job.ownerUnknown = false;
    check(firmware_store_save(dir, &job) && !firmware_store_load(dir, &saved) &&
          saved.phase == FW_APPLYING, "Incomplete verification cannot mark success");
    job.versionVerified = true;
    job.settingsVerified = true;
    snprintf(job.observed, sizeof(job.observed), "%s", job.target);
    check(firmware_store_save(dir, &job) && firmware_store_load(dir, &saved) &&
          saved.settingsVerified && saved.versionVerified, "Verified target recorded");
    job.observed[2] = '8';
    check(firmware_store_save(dir, &job) && !firmware_store_load(dir, &saved),
          "Wrong observed firmware cannot mark success");
    job.phase = FW_REVIEW;
    check(firmware_store_save(dir, &job) && firmware_store_load(dir, &saved) &&
          saved.phase == FW_REVIEW, "Out-of-band change retained for review");
    job.toolHash[0] = 'z';
    check(firmware_store_save(dir, &job) && !firmware_store_load(dir, &saved),
          "Non-hex updater hash rejected");
    job.toolHash[0] = '0';
    job.id = -1;
    check(firmware_store_save(dir, &job) && !firmware_store_load(dir, &saved),
          "Invalid job identifier rejected");
    job.id = 7;
    put_file(JOURNAL, "{");
    check(!firmware_store_load(dir, &saved), "Truncated journal rejected");
    put_file(JOURNAL, "{\"enroll\":false,\"enroll\":true}");
    check(!firmware_store_load(dir, &saved), "Duplicate journal key rejected");

    put_file(TOKEN, HASH "\n");
    badToken[7] = 'a';
    check(!firmware_authenticated(dir, badToken) &&
          firmware_authenticated(dir, "Bearer " HASH) &&
          !firmware_authenticated(dir, NULL) && !firmware_authenticated(dir, HASH) &&
          !firmware_authenticated(dir, "Bearer " HASH "0"), "Exact local bearer required");
    if (geteuid() == 0) {
        check(!chown(TOKEN, 65534, -1) && !firmware_authenticated(dir, "Bearer " HASH)
              && !chown(TOKEN, 0, -1), "Foreign token owner rejected");
    }
    check(!chmod(TOKEN, 0644) && !firmware_authenticated(dir, "Bearer " HASH) &&
          !chmod(TOKEN, 0600), "Public token rejected");
    check(!rename(TOKEN, "secret") && !symlink("../secret", TOKEN) &&
          !firmware_authenticated(dir, "Bearer " HASH), "Symlinked token rejected");
    permits(dir, &job);

    check(!mkfifo(FW_SITE_LOCK, 0600) && firmware_site_lock() < 0 &&
          !unlink(FW_SITE_LOCK), "Only a regular file can be a site lock");
    put_file(FW_SITE_LOCK, "lock");
    check(!chmod(FW_SITE_LOCK, 0644) && firmware_site_lock() < 0 &&
          !chmod(FW_SITE_LOCK, 0600), "Site lock must be private");
    lock = firmware_site_lock();
    check(lock >= 0 && firmware_site_lock() < 0, "Maintenance lock is exclusive");
    close(lock);
    lock = firmware_site_lock();
    check(lock >= 0, "Maintenance lock released");
    close(lock);
    close(dir);
    unlink(FW_SITE_LOCK);
    unlink(TOKEN);
    unlink(JOURNAL);
    unlink("secret");
    rmdir(FW_DIR);
    if (chdir("..") || rmdir(workDir)) {
        return 1;
    }
    return 0;
}
