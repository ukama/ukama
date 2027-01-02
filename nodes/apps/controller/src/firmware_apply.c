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
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "firmware.h"
#include "time_util.h"

#if CONTROLLER_VENDOR_TEST == 1
#define TRANSFER_SECONDS 4
#define VERIFY_SECONDS   5
#else
#define TRANSFER_SECONDS 300
#define VERIFY_SECONDS   90
#endif

bool firmware_transfer_enabled(const FirmwareManifest *manifest) {

#if CONTROLLER_VENDOR_TEST == 1
    return !strcmp(manifest->updater, "dup") || !strcmp(manifest->updater, "xupd");
#elif defined(__aarch64__) && CONTROLLER_VENDOR_QUALIFIED == 1 && \
      CONTROLLER_DUP_QUALIFIED == 1
    /* No field xupd profile until its invocation and runtime are confirmed. */
    return !strcmp(manifest->updater, "dup") &&
           !strcmp(manifest->format, "dup");
#else
    (void)manifest;
    return false;
#endif
}

static bool same_settings(const FirmwareSettings *actual,
                          const FirmwareSettings *approved) {

    return actual->nominalV == approved->nominalV &&
           actual->batteryType == approved->batteryType &&
           actual->absorptionCv == approved->absorptionCv &&
           actual->floatCv == approved->floatCv &&
           actual->maxCurrentDa == approved->maxCurrentDa &&
           actual->equalizationDays == approved->equalizationDays &&
           actual->deviceMode == approved->deviceMode &&
           actual->networkMode == approved->networkMode;
}

static void verify_charger(Firmware *fw, FirmwareJob *job) {

    MetricsSnapshot snap = {0};
    FirmwareSettings actual = {0};
    uint64_t deadline = time_monotonic_ms() + VERIFY_SECONDS * 1000;
    uint64_t connection = 0;
    uint64_t firstSample = 0;
    const char *reason = "verification_timeout";

    while (!atomic_load(&fw->stopping) && time_monotonic_ms() < deadline) {
        metrics_store_get(fw->store, &snap);
        if (snap.linkState == LINK_IDENTITY_MISMATCH) {
            reason = "unexpected_charger";
            break;
        }
        if (!firmware_identity_fresh(&snap) ||
            snap.connectionId <= (uint64_t)job->connection) {
            usleep(100000);
            continue;
        }
        if (strcasecmp(snap.data.product_id, job->pid) ||
            strcmp(snap.data.serial, job->serial)) {
            reason = "unexpected_charger";
            break;
        }

        snprintf(job->observed, sizeof(job->observed), "%s", snap.data.firmware);
        if (strcmp(job->target, job->observed)) {
            reason = "target_version_mismatch";
            break;
        }
        if (snap.connectionId != connection) {
            connection = snap.connectionId;
            firstSample = snap.lastGoodMonoMs;
        }
        if (snap.lastGoodMonoMs <= firstSample) {
            usleep(100000);
            continue;
        }

        job->versionVerified = true;
        if (sample_loop_settings(fw->sampler, &snap, &actual)) {
            reason = "settings_unavailable";
        } else if (!same_settings(&actual, &fw->manifest.settings)) {
            reason = "settings_mismatch";
        } else if (!atomic_load(&fw->stopping) && time_monotonic_ms() < deadline) {
            job->settingsVerified = true;
            firmware_commit(fw, job, FW_DONE, "verified_control_held");
            return;
        }
        break;
    }

    if (atomic_load(&fw->stopping)) {
        reason = "verification_interrupted";
    }
    firmware_commit(fw, job, FW_REVIEW, reason);
}

/* No shell, inherited credentials, remote arguments or environment overrides.
 * Pass the cooperative site lock across exec so an orphan retains exclusion. */
static int launch_updater(Firmware *fw, int lock, char *device, pid_t *pid) {

    char *args[] = {fw->manifest.updater, "-s", device, "-f",
                    FW_STAGE "/" VENDOR_IMAGE, NULL};
    char *env[] = {"PATH=/usr/bin:/bin", "LC_ALL=C", NULL};
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attrs;
    sigset_t signals = {0};
    int result = -1;

#if CONTROLLER_VENDOR_TEST == 1
    if (strncmp(device, "/dev/pts/", 9) || !device[9] ||
        strspn(device + 9, "0123456789") != strlen(device + 9)) {
        return -1;
    }
#endif

    if (!firmware_transfer_enabled(&fw->manifest) ||
        atomic_load(&fw->stopping) || posix_spawnattr_init(&attrs)) {
        return -1;
    }
    if (!posix_spawn_file_actions_init(&actions)) {
        sigemptyset(&signals);
        if (!posix_spawnattr_setsigmask(&attrs, &signals) &&
            !posix_spawnattr_setflags(&attrs, POSIX_SPAWN_SETSIGMASK) &&
            !posix_spawn_file_actions_adddup2(&actions, lock, 3)) {
            result = posix_spawn(pid, FW_STAGE "/" VENDOR_TOOL, &actions,
                                 &attrs, args, env);
        }
        posix_spawn_file_actions_destroy(&actions);
    }
    posix_spawnattr_destroy(&attrs);

    return result;
}

/* A deadline is a reason to hold, never a reason to kill a flash in progress. */
static bool wait_updater(Firmware *fw, FirmwareJob *job, pid_t pid) {

    uint64_t deadline = time_monotonic_ms() + TRANSFER_SECONDS * 1000;
    int status = 0;
    pid_t result = 0;
    bool timedOut = false;

    for (;;) {
        result = waitpid(pid, &status, WNOHANG);
        if (result == pid) {
            job->ownerUnknown = false;
            timedOut = timedOut || time_monotonic_ms() >= deadline;
            if (timedOut || !WIFEXITED(status) || WEXITSTATUS(status)) {
                firmware_commit(fw, job, FW_REVIEW,
                                timedOut ? "updater_timeout" : "updater_failed");
                return false;
            }
            return true;
        }
        if ((result < 0 && errno != EINTR) || atomic_load(&fw->stopping)) {
            firmware_commit(fw, job, FW_REVIEW, "updater_ownership_unknown");
            return false;
        }
        if (!timedOut && time_monotonic_ms() >= deadline) {
            timedOut = true;
            firmware_commit(fw, job, FW_REVIEW, "updater_timeout");
        }
        usleep(100000);
    }
}

static bool release_matches(Firmware *fw, const FirmwareJob *job) {

    FirmwareManifest release = {0};
    VendorResult result = VENDOR_INVALID;

    result = vendor_load(&release, FW_PACKAGE "/manifest.json",
                         FW_PACKAGE "/manifest.sig", FW_DIR "/release.pem");

    return result == VENDOR_OK && !strcmp(release.digest, job->digest) &&
           !strcmp(release.digest, fw->manifest.digest) &&
           vendor_check(&release, job->pid, job->before) == VENDOR_OK &&
           firmware_transfer_enabled(&release) &&
           vendor_verify(&release, FW_STAGE) == VENDOR_OK;
}

void firmware_transfer(Firmware *fw, FirmwareJob *job) {

    MetricsSnapshot snap = {0};
    const char *port = fw->sampler->config->serialPort;
    char device[PATH_MAX] = {0};
    struct stat before = {0};
    struct stat after = {0};
    pid_t pid = -1;
    int lock = -1;
    bool transferred = false;

    if (job->phase != FW_PREPARED) {
        return;
    }

    lock = firmware_site_lock();
    if (lock < 0) {
        firmware_commit(fw, job, FW_FAILED, "site_lock_unavailable");
        return;
    }

    if (!release_matches(fw, job)) {
        firmware_commit(fw, job, FW_FAILED, "release_verification_failed");
        goto done;
    }

    metrics_store_get(fw->store, &snap);
    if (!firmware_identity_fresh(&snap) ||
        snap.connectionId != (uint64_t)job->connection ||
        strcasecmp(snap.data.product_id, job->pid) ||
        strcmp(snap.data.serial, job->serial) || strcmp(snap.data.firmware, job->before) ||
        !realpath(port, device) || strcmp(device, snap.device) ||
        stat(device, &before) || !S_ISCHR(before.st_mode)) {
        firmware_commit(fw, job, FW_FAILED, "identity_changed");
        goto done;
    }

    if (atomic_load(&fw->stopping) || time(NULL) >= job->deadline ||
        !firmware_permitted(fw->dir, job, true)) {
        firmware_commit(fw, job, FW_FAILED, "authorization_expired");
        goto done;
    }

    job->deadline = time(NULL) + TRANSFER_SECONDS;
    job->ownerUnknown = true;
    if (!firmware_commit(fw, job, FW_APPLYING, "apply_intent")) {
        job->ownerUnknown = false;
        goto done;
    }
    if (sample_loop_suspend(fw->sampler, &snap)) {
        job->ownerUnknown = false;
        firmware_commit(fw, job, FW_REVIEW, "handoff_failed");
        goto done;
    }

    if (stat(port, &after) || before.st_dev != after.st_dev ||
        before.st_ino != after.st_ino || before.st_rdev != after.st_rdev ||
        launch_updater(fw, lock, device, &pid)) {
        job->ownerUnknown = false;
        firmware_commit(fw, job, FW_REVIEW, "updater_not_started");
    } else {
        transferred = wait_updater(fw, job, pid);
    }

    if (!job->ownerUnknown) {
        sample_loop_resume(fw->sampler);
    }
    if (transferred) {
        job->deadline = time(NULL) + VERIFY_SECONDS;
        job->observed[0] = '\0';
        if (firmware_commit(fw, job, FW_VERIFYING, "waiting_for_charger")) {
            verify_charger(fw, job);
        }
    }

done:
    close(lock);
}
