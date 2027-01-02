/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "firmware.h"
#include "http_status.h"
#include "usys_log.h"
#include "web_client.h"

#define PREPARE_SECONDS 900

static bool downloads_enabled(void) {

#if CONTROLLER_VENDOR_TEST == 1 || \
    (defined(__aarch64__) && CONTROLLER_VENDOR_QUALIFIED == 1)
    return true;
#else
    return false;
#endif
}

static bool same_device(const FirmwareJob *job, const MetricsSnapshot *snap) {

    return !strcasecmp(job->pid, snap->data.product_id) &&
           !strcmp(job->serial, snap->data.serial);
}

static bool requires_hold(FirmwarePhase phase) {

    return phase == FW_APPLYING || phase == FW_VERIFYING ||
           phase == FW_REVIEW || phase == FW_DONE;
}

static const char *blocked(const Firmware *fw, const MetricsSnapshot *snap) {

    VendorResult result = fw->release;

    if (fw->job.phase == FW_REVIEW) {
        return fw->job.reason;
    }
    if (result != VENDOR_OK) {
        return vendor_reason(result);
    }
    if (!firmware_identity_fresh(snap)) {
        return "identity_unavailable";
    }
    result = vendor_check(&fw->manifest, snap->data.product_id, snap->data.firmware);
    if (result != VENDOR_OK) {
        return vendor_reason(result);
    }
    if (!downloads_enabled()) {
        return "vendor_disabled";
    }
    if (!fw->storageReady || !fw->job.before[0]) {
        return "journal_unavailable";
    }
    if (requires_hold(fw->job.phase)) {
        return "local_review_required";
    }
    if (!same_device(&fw->job, snap) || strcmp(fw->job.before, snap->data.firmware)) {
        return "identity_changed";
    }
    if (!firmware_transfer_enabled(&fw->manifest)) {
        return "updater_unqualified";
    }

    return NULL;
}

json_t *firmware_status(Firmware *fw) {

    MetricsSnapshot snap = {0};
    const ControllerData *data = &snap.data;
    const char *reason = NULL;
    const char *target = NULL;
    const char *digest = NULL;
    json_t *obj = NULL;
    bool fresh = false;

    pthread_mutex_lock(&fw->lock);
    metrics_store_get(fw->store, &snap);
    fresh = firmware_identity_fresh(&snap);
    reason = blocked(fw, &snap);
    if (!reason && fw->action != FW_NONE) {
        reason = "busy";
    }
    if (fw->release == VENDOR_OK) {
        target = fw->manifest.target;
        digest = fw->manifest.digest;
    }

    obj = json_pack("{s:s,s:b,s:s?,s:s?,s:s?,s:s?,s:s?,s:I,s:b,s:s,"
                    "s:b,s:b,s:b,s:b,s:b,s:b,s:s,s:o}",
                    "source", "VENDOR", "identity_fresh", fresh,
                    "pid", fresh ? data->product_id : NULL,
                    "serial", fresh ? data->serial : NULL,
                    "installed_version", fresh ? data->firmware : NULL,
                    "target_version", target, "manifest_sha256", digest,
                    "connection_id", (json_int_t)snap.connectionId,
                    "eligible", !reason, "reason", reason ? reason : "eligible",
                    "busy", fw->action != FW_NONE,
                    "storage_ready", fw->storageReady,
                    "control_hold", !fw->storageReady || requires_hold(fw->job.phase),
                    "charge_authorized", false,
                    "downloads_enabled", downloads_enabled(),
                    "transfer_enabled", firmware_transfer_enabled(&fw->manifest),
                    "probe", fw->probe, "job", firmware_job_json(&fw->job));
    pthread_mutex_unlock(&fw->lock);

    return obj;
}

static void bind_device(FirmwareJob *job, const MetricsSnapshot *snap) {

    job->connection = (json_int_t)snap->connectionId;
    snprintf(job->pid, sizeof(job->pid), "%s", snap->data.product_id);
    snprintf(job->serial, sizeof(job->serial), "%s", snap->data.serial);
    snprintf(job->before, sizeof(job->before), "%s", snap->data.firmware);
    snprintf(job->observed, sizeof(job->observed), "%s", snap->data.firmware);
}

static void review_alarm(Firmware *fw, const char *reason) {

    if (metrics_store_set_alarm(fw->store, ALARM_FIRMWARE_REVIEW,
                                SEVERITY_CRITICAL, reason)) {
        alarms_send_notification(fw->config, ALARM_FIRMWARE_REVIEW,
                                 SEVERITY_CRITICAL, reason);
    }
}

static bool journal_matches(Firmware *fw) {

    FirmwareJob disk = {0};
    json_t *expected = NULL;
    json_t *actual = NULL;
    bool match = false;

    if (!fw->storageReady || !firmware_store_load(fw->dir, &disk)) {
        return false;
    }

    expected = firmware_job_json(&fw->job);
    actual = firmware_job_json(&disk);
    match = expected && actual && json_equal(expected, actual);
    json_decref(expected);
    json_decref(actual);
    return match;
}

/* Only the maintenance worker writes the journal. Publish after fsync. */
bool firmware_commit(Firmware *fw, FirmwareJob *job, FirmwarePhase phase,
                     const char *reason) {

    bool saved = false;

    job->updated = time(NULL);
    job->phase = phase;
    snprintf(job->reason, sizeof(job->reason), "%s", reason);

    saved = journal_matches(fw) && firmware_store_save(fw->dir, job);
    if (!saved) {
        job->phase = FW_REVIEW;
        snprintf(job->reason, sizeof(job->reason), "journal_failure");
    }

    pthread_mutex_lock(&fw->lock);
    fw->job = *job;
    fw->storageReady = saved;
    pthread_mutex_unlock(&fw->lock);

    usys_log_info("firmware: job %lld %s %s", (long long)job->id,
                  firmware_phase(job->phase), job->reason);
    if (job->phase == FW_REVIEW) {
        review_alarm(fw, job->reason);
    }
    return saved;
}

static bool cleanup_stage(void) {

    struct stat info = {0};

    if (lstat(FW_STAGE, &info)) {
        return errno == ENOENT;
    }
    if (!S_ISDIR(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 0077)) {
        return false;
    }

    return vendor_cleanup(FW_STAGE) == 0 && rmdir(FW_STAGE) == 0;
}

static void finish_job(Firmware *fw, FirmwareJob *job, FirmwarePhase phase,
                       const char *reason) {

    if (!cleanup_stage()) {
        phase = FW_REVIEW;
        reason = "cleanup_failed";
    }
    firmware_commit(fw, job, phase, reason);
}

static void prepare(Firmware *fw, const MetricsSnapshot *snap, json_int_t id) {

    const FirmwareManifest *manifest = &fw->manifest;
    FirmwareJob job = {0};
    VendorResult result = VENDOR_OK;
    MetricsSnapshot current = {0};

    job.id = id;
    job.deadline = time(NULL) + PREPARE_SECONDS;
    bind_device(&job, snap);
    snprintf(job.target, sizeof(job.target), "%s", manifest->target);
    snprintf(job.digest, sizeof(job.digest), "%s", manifest->digest);
    snprintf(job.imageHash, sizeof(job.imageHash), "%s", manifest->image.sha256);
    snprintf(job.toolHash, sizeof(job.toolHash), "%s", manifest->tool.sha256);

    if (!firmware_commit(fw, &job, FW_PREPARING, "downloading")) {
        return;
    }
    if (mkdir(FW_STAGE, 0700)) {
        firmware_commit(fw, &job, FW_REVIEW, "stage_unavailable");
        return;
    }

    result = vendor_download(manifest, FW_STAGE);
    if (result != VENDOR_OK) {
        finish_job(fw, &job, FW_FAILED, vendor_reason(result));
        return;
    }

    metrics_store_get(fw->store, &current);
    if (atomic_load(&fw->stopping) || time(NULL) >= job.deadline ||
        current.connectionId != snap->connectionId ||
        !firmware_identity_fresh(&current) || !same_device(&job, &current) ||
        strcmp(current.data.firmware, job.before)) {
        finish_job(fw, &job, FW_FAILED, "preparation_invalidated");
        return;
    }

    if (!firmware_commit(fw, &job, FW_PREPARED, "awaiting_apply")) {
        cleanup_stage();
    }
}

static void observe(Firmware *fw, FirmwareJob *job) {

    MetricsSnapshot snap = {0};
    const char *expected = job->versionVerified ? job->target : job->before;

    if (!fw->storageReady || job->phase == FW_REVIEW) {
        return;
    }

    if (!journal_matches(fw)) {
        finish_job(fw, job, FW_REVIEW, "journal_failure");
        return;
    }

    metrics_store_get(fw->store, &snap);
    if (job->phase == FW_PREPARED && time(NULL) >= job->deadline) {
        finish_job(fw, job, FW_FAILED, "expired");
    } else if (snap.linkState == LINK_IDENTITY_MISMATCH) {
        if (job->pid[0]) {
            job->versionVerified = false;
            job->settingsVerified = false;
            finish_job(fw, job, FW_REVIEW, "unexpected_charger");
        }
    } else if (firmware_identity_fresh(&snap)) {
        if (!job->pid[0]) {
            bind_device(job, &snap);
            firmware_commit(fw, job, FW_IDLE, "enrolled");
        } else if (!same_device(job, &snap) || strcmp(expected, snap.data.firmware)) {
            snprintf(job->observed, sizeof(job->observed), "%s", snap.data.firmware);
            job->versionVerified = false;
            job->settingsVerified = false;
            finish_job(fw, job, FW_REVIEW, "out_of_band_change");
        } else if (job->phase == FW_PREPARED &&
                   (json_int_t)snap.connectionId != job->connection) {
            finish_job(fw, job, FW_FAILED, "connection_changed");
        }
    }
}

static void *maintenance_worker(void *arg) {

    Firmware *fw = arg;
    FirmwareJob job = {0};
    FirmwareAction action = FW_NONE;
    MetricsSnapshot snap = {0};
    struct timespec wake = {0};
    json_int_t id = 0;
    int result = 0;

    pthread_mutex_lock(&fw->lock);
    while (!atomic_load(&fw->stopping)) {
        if (fw->action == FW_NONE) {
            clock_gettime(CLOCK_REALTIME, &wake);
            wake.tv_sec++;
            pthread_cond_timedwait(&fw->wake, &fw->lock, &wake);
        }
        if (atomic_load(&fw->stopping)) {
            break;
        }
        /* Reserve the worker until any change discovered here is durable. */
        if (fw->action == FW_NONE) {
            fw->action = FW_OBSERVE;
        }
        action = fw->action;
        job = fw->job;
        id = fw->requestedId;
        snap = fw->requested;
        pthread_mutex_unlock(&fw->lock);

        if (action == FW_OBSERVE) {
            observe(fw, &job);
        } else if (action == FW_PROBE) {
            result = sample_loop_ping(fw->sampler, &snap);
        } else if (action == FW_PREPARE) {
            prepare(fw, &snap, id);
        } else if (action == FW_APPLY) {
            firmware_transfer(fw, &job);
            if (!job.ownerUnknown && !cleanup_stage()) {
                firmware_commit(fw, &job, FW_REVIEW, "cleanup_failed");
            }
        }

        pthread_mutex_lock(&fw->lock);
        if (action == FW_PROBE) {
            fw->probe = result ? "failed" : "passed";
        }
        fw->action = FW_NONE;
    }
    pthread_mutex_unlock(&fw->lock);
    return NULL;
}

int firmware_request(Firmware *fw, FirmwareAction action, json_int_t id,
                     const char **reason) {

    MetricsSnapshot snap = {0};
    int status = HttpStatus_Conflict;
    const char *why = NULL;

    pthread_mutex_lock(&fw->lock);
    metrics_store_get(fw->store, &snap);
    if (fw->action != FW_NONE || atomic_load(&fw->stopping)) {
        why = "busy";
    } else if (!fw->monitoring || fw->job.phase == FW_REVIEW) {
        why = "local_review_required";
    } else if (!firmware_identity_fresh(&snap)) {
        why = "identity_unavailable";
    } else if (action == FW_PROBE) {
        if (fw->job.phase == FW_PREPARED) {
            why = "job_pending";
        }
    } else if ((why = blocked(fw, &snap)) != NULL) {
        status = HttpStatus_Conflict;
    } else if (action == FW_PREPARE) {
        if (fw->job.phase == FW_PREPARED || id <= fw->job.id) {
            why = "duplicate_or_pending_job";
        }
    } else if (action != FW_APPLY || fw->job.phase != FW_PREPARED ||
               id != fw->job.id || time(NULL) >= fw->job.deadline ||
               (json_int_t)snap.connectionId != fw->job.connection) {
        why = "job_not_prepared";
    } else if (!firmware_permitted(fw->dir, &fw->job, false)) {
        why = "permit_required";
        status = HttpStatus_Forbidden;
    }

    if (!why) {
        fw->action = action;
        fw->requested = snap;
        fw->requestedId = id;
        if (action == FW_PROBE) {
            fw->probe = "pending";
        }
        pthread_cond_signal(&fw->wake);
        status = HttpStatus_Accepted;
    }

    *reason = why ? why : "accepted";
    pthread_mutex_unlock(&fw->lock);
    return status;
}

static void recover(Firmware *fw) {

    FirmwareJob job = {0};

    /* A factory install without a store keeps the DEV-05 monitor. A damaged
     * or locked store cannot establish that an old updater released the port. */
    if (fw->dir < 0 && errno == ENOENT) {
        return;
    }
    fw->storageReady = firmware_store_load(fw->dir, &job);
    if (!fw->storageReady) {
        fw->job.phase = FW_REVIEW;
        fw->job.ownerUnknown = true;
        snprintf(fw->job.reason, sizeof(fw->job.reason), "journal_unavailable");
        return;
    }

    fw->job = job;
    if (job.phase == FW_PREPARING || job.phase == FW_PREPARED) {
        finish_job(fw, &job, FW_FAILED, "interrupted_before_apply");
    } else if (job.phase == FW_APPLYING || job.phase == FW_VERIFYING) {
        /* Never repeat a transfer or move the hold based on a process exit. */
        if (job.ownerUnknown) {
            firmware_commit(fw, &job, FW_REVIEW, "updater_ownership_unknown");
        } else {
            finish_job(fw, &job, FW_REVIEW, "interrupted_verification");
        }
    } else if (job.id && !job.ownerUnknown && !cleanup_stage()) {
        firmware_commit(fw, &job, FW_REVIEW, "cleanup_failed");
    }
}

static void close_context(Firmware *fw) {

    if (fw->monitoring) {
        sample_loop_stop(fw->sampler);
    }
    if (fw->dir >= 0) {
        close(fw->dir);
    }
    pthread_cond_destroy(&fw->wake);
    pthread_mutex_destroy(&fw->lock);
}

int firmware_start(Firmware *fw, SampleLoop *sampler, const Config *config,
                   const ControllerDriver *driver, MetricsStore *store) {

    const char *serial = NULL;
    const char *pid = NULL;

    if (pthread_mutex_init(&fw->lock, NULL)) {
        return -1;
    }
    if (pthread_cond_init(&fw->wake, NULL)) {
        pthread_mutex_destroy(&fw->lock);
        return -1;
    }

    atomic_init(&fw->stopping, false);
    fw->config = config;
    fw->store = store;
    fw->sampler = sampler;
    fw->probe = "not_run";
    fw->release = vendor_load(&fw->manifest, FW_PACKAGE "/manifest.json",
                              FW_PACKAGE "/manifest.sig", FW_DIR "/release.pem");
    fw->dir = firmware_store_open();
    recover(fw);

    if (fw->job.pid[0]) {
        pid = fw->job.pid;
        serial = fw->job.serial;
    }
    if (fw->job.ownerUnknown ||
        (serial && config->expectedSerial && strcmp(config->expectedSerial, serial))) {
        fw->job.phase = FW_REVIEW;
        if (!fw->job.ownerUnknown) {
            snprintf(fw->job.reason, sizeof(fw->job.reason), "configured_serial_changed");
        }
        metrics_store_set_error(store, LINK_MAINTENANCE, fw->job.reason);
    } else if (sample_loop_start_pinned(sampler, config, driver, store, pid, serial)) {
        close_context(fw);
        return -1;
    } else {
        fw->monitoring = true;
    }

    if (fw->job.phase == FW_REVIEW) {
        review_alarm(fw, fw->job.reason);
    }
    if (pthread_create(&fw->worker, NULL, maintenance_worker, fw)) {
        close_context(fw);
        return -1;
    }

    return 0;
}

void firmware_stop(Firmware *fw) {

    atomic_store(&fw->stopping, true);
    vendor_cancel();
    pthread_mutex_lock(&fw->lock);
    pthread_cond_signal(&fw->wake);
    pthread_mutex_unlock(&fw->lock);
    pthread_join(fw->worker, NULL);
    close_context(fw);
}
