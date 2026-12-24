/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#include "installer.h"
#include "lifecycle_guard.h"
#include "readiness.h"
#include "state_store.h"
#include "sync.h"
#include "supervisor.h"
#include "update.h"
#include "usys_log.h"
#include "web_client.h"

#define GOOD_SAMPLES 2

/* Only the supervisor may change the app or the current link. */
struct Stage {
    pthread_t thread;
    atomic_bool done;
    Config *config;
    App target;
    char *hub;
    const char *digest;
    char *version;
};

static bool save(StarterContext *ctx, App *app) {

    bool ok = state_store_save(ctx->config, ctx->spaceList);

    app->update.dirty = !ok;
    return ok;
}

static void set_reason(Update *u, const char *reason) {

    snprintf(u->reason, sizeof(u->reason), "%s", reason);
}

static void finish(StarterContext *ctx, App *app, UpdatePhase phase,
                   const char *reason) {

    Update *u = &app->update;

    u->phase = phase;
    if (reason) {
        set_reason(u, reason);
    }
    save(ctx, app);
    lifecycle_guard_end(app);
    usys_log_info("update: %s/%s id=%s phase=%d reason=%s",
                  app->space, app->name, u->id, phase, u->reason);
}

static void *stage_package(void *arg) {

    Stage *stage = arg;
    App *target = &stage->target;

    installer_stage(stage->config, target, target->tag, stage->hub,
                    stage->digest, &stage->version);
    atomic_store(&stage->done, true);
    return NULL;
}

static char *join_stage(App *app) {

    Stage *stage = app->stage;
    char *version = NULL;

    pthread_join(stage->thread, NULL);
    version = stage->version;
    free(stage->hub);
    free(stage);
    app->stage = NULL;
    return version;
}

void update_shutdown(App *app) {

    if (app->stage) {
        free(join_stage(app));
        app->update.phase = UPDATE_FAILED;
        set_reason(&app->update, "interrupted-staging");
    }
}

static bool start_stage(StarterContext *ctx, App *app, Action *action) {

    Update *u = &app->update;
    Stage *stage = calloc(1, sizeof(*stage));

    if (!stage) {
        return false;
    }
    atomic_init(&stage->done, false);
    stage->config = ctx->config;
    stage->target.space = app->space;
    stage->target.name = app->name;
    stage->target.cmd = app->cmd;
    stage->target.tag = u->requested;
    stage->hub = action->hub;
    if (*u->digest) {
        stage->digest = u->digest;
    }
    if (pthread_create(&stage->thread, NULL, stage_package, stage)) {
        free(stage);
        return false;
    }

    action->hub = NULL;
    app->stage = stage;
    return true;
}

static bool running(App *app) {

    siginfo_t info = {0};

    if (app->pid <= 0 || app->state != APP_STATE_RUNNING) {
        return false;
    }

    /* Leave exit processing to the supervisor's normal reap path. */
    return !waitid(P_PID, app->pid, &info, WEXITED | WNOHANG | WNOWAIT) &&
           !info.si_pid;
}

static bool healthy(Config *config, App *app) {

    AppReadyResponse ready = {0};

    if (!installer_current(config, app) || !wc_app_ping(config, app)) {
        return false;
    }
    health_progress();

    if (!wc_app_version_matches(config, app, app->tag)) {
        return false;
    }
    health_progress();

    if (app->readinessRequired &&
        (!wc_app_ready(config, app, &ready) || ready.status != 200 ||
         !ready.ready)) {
        return false;
    }
    return running(app);
}

void update_init(Update *u, const App *app, const Action *action) {

    memset(u, 0, sizeof(*u));
    u->phase = UPDATE_STAGING;
    strcpy(u->id, action->operationId);
    strcpy(u->requested, action->tag);
    strcpy(u->digest, action->digest);

    /* The first start restores the old release even with zero retries. */
    u->restoreLimit = app->health.maxRestarts + 1;
    u->recoveryAllowed = policy_can_recover(app, true);
}

void update_begin(StarterContext *ctx, App *app, Action *action) {

    Update *u = &app->update;

    update_init(u, app, action);
    u->generation = app->generation;
    u->pid = app->pid;
    if (app->recoveryRequested || !running(app) ||
        !installer_valid_tag(app->tag) ||
        strlen(app->tag) >= sizeof(u->previous)) {
        finish(ctx, app, UPDATE_FAILED, "no-running-release");
        return;
    }

    strcpy(u->previous, app->tag);
    if (installer_tag_matches(u->requested, u->previous)) {
        finish(ctx, app, UPDATE_FAILED, "already-running");
        return;
    }

    if (!save(ctx, app) || !start_stage(ctx, app, action)) {
        finish(ctx, app, UPDATE_FAILED, "cannot-stage");
    }
}

static void watch_instance(App *app, time_t deadline) {

    Update *u = &app->update;

    u->pid = app->pid;
    u->generation = app->generation;
    u->good = 0;
    u->checked = 0;
    u->deadline = deadline;
}

static void rollback(StarterContext *ctx, App *app, const char *reason) {

    Update *u = &app->update;

    ctx->updateInProgress = true;
    sync_end(u->id);
    u->phase = UPDATE_ROLLBACK;
    u->restoring = false;
    u->deadline = 0;
    set_reason(u, reason);
    save(ctx, app);
    usys_log_warn("update: restoring %s/%s to %s: %s",
                  app->space, app->name, u->previous, reason);
}

/* Record the predecessor before either stopping it or switching current. */
static void activate(StarterContext *ctx, App *app, char *version) {

    Config *config = ctx->config;
    Update *u = &app->update;
    char *previous = NULL;
    time_t now = 0;

    if (!version || strlen(version) >= sizeof(u->candidate) ||
        installer_tag_matches(version, u->previous)) {
        free(version);
        finish(ctx, app, UPDATE_FAILED, "invalid-package");
        return;
    }

    strcpy(u->candidate, version);
    if (app->generation != u->generation || app->pid != u->pid ||
        app->recoveryRequested || !healthy(config, app) ||
        !lifecycle_guard_begin(app)) {
        free(version);
        finish(ctx, app, UPDATE_FAILED, "baseline-unavailable");
        return;
    }

    previous = strdup(u->previous);
    now = health_now();
    if (!previous || !now || !running(app) || !installer_current(config, app)) {
        free(previous);
        free(version);
        finish(ctx, app, UPDATE_FAILED, "baseline-changed");
        return;
    }

    free(app->lastGoodTag);
    app->lastGoodTag = previous;
    u->phase = UPDATE_TRIAL;
    if (!save(ctx, app)) {
        free(version);
        finish(ctx, app, UPDATE_FAILED, "trial-write-failed");
        return;
    }

    if (!supervisor_stop_app(ctx->supervisor, app, APP_REASON_UPDATE)) {
        free(version);
        finish(ctx, app, UPDATE_FAILED, "stop-failed");
        return;
    }

    free(app->tag);
    app->tag = version;
    if (!installer_switch_current(config, app)) {
        rollback(ctx, app, "switch-failed");
        return;
    }

    if (!supervisor_start_app(ctx->supervisor, app)) {
        rollback(ctx, app, "launch-failed");
        return;
    }
    /* Stopping the predecessor must not consume the trial window. */
    u->started = time(NULL);
    u->until = u->started + app->updatePolicy.trialSec;
    watch_instance(app, health_now() + app->updatePolicy.trialSec);
    if (!save(ctx, app)) {
        rollback(ctx, app, "trial-write-failed");
    }
}

static void commit(StarterContext *ctx, App *app) {

    Update *u = &app->update;
    char *version = strdup(app->tag);
    char *previous = app->lastGoodTag;

    if (!version) {
        rollback(ctx, app, "commit-allocation-failed");
        return;
    }

    app->lastGoodTag = version;
    u->committed = true;
    u->started = time(NULL);

    /* Disabling rollback only skips observation after a proven trial. */
    if (app->updatePolicy.rollback) {
        u->phase = UPDATE_OBSERVING;
        u->until = u->started + app->updatePolicy.observeSec;
        u->deadline = health_now() + app->updatePolicy.observeSec;
    } else {
        u->phase = UPDATE_COMPLETED;
        u->until = u->started;
        u->deadline = 0;
    }
    if (!save(ctx, app)) {
        app->lastGoodTag = previous;
        free(version);
        u->committed = false;
        rollback(ctx, app, "commit-write-failed");
        return;
    }
    free(previous);
    lifecycle_guard_end(app);
    usys_log_info("update: committed %s/%s %s", app->space, app->name,
                  app->tag);
}

/* A failed readiness check alone is never evidence for partition B. */
static void restore_failed(StarterContext *ctx, App *app,
                           const char *reason, bool local) {

    finish(ctx, app, UPDATE_ROLLBACK_FAILED, reason);
    if (local && app->update.recoveryAllowed &&
        policy_can_recover(app, true)) {
        app->recoveryRequested = true;
        health_request(&ctx->health, app->space, app->name);
    }
}

static void retry_restore(StarterContext *ctx, App *app) {

    Update *u = &app->update;
    int delay = 0;

    u->restoring = false;
    if (u->attempts >= u->restoreLimit) {
        restore_failed(ctx, app, "previous-launch-failed", true);
        return;
    }
    delay = 1U << u->attempts;
    if (delay > ctx->config->restartMaxBackoffSec) {
        delay = ctx->config->restartMaxBackoffSec;
    }
    u->deadline = health_now() + delay;
}

/* One restoration per operation. Retries can only start the pinned release. */
static void restore(StarterContext *ctx, App *app) {

    Update *u = &app->update;
    char *previous = NULL;

    if (health_now() < u->deadline) {
        return;
    }
    if (u->attempts >= u->restoreLimit) {
        restore_failed(ctx, app, "interrupted-restore", false);
        return;
    }

    if ((!app->guardActive || !app->guardToken) &&
        !lifecycle_guard_begin(app)) {
        restore_failed(ctx, app, "guard-unavailable", false);
        return;
    }

    previous = strdup(u->previous);
    if (!previous) {
        restore_failed(ctx, app, "restore-allocation-failed", false);
        return;
    }

    free(app->lastGoodTag);
    app->lastGoodTag = previous;
    if (app->pid && !supervisor_stop_app(ctx->supervisor, app,
                                         APP_REASON_UPDATE)) {
        restore_failed(ctx, app, "candidate-stop-failed", true);
        return;
    }

    if (!u->attempts) {
        if (!installer_revert_to_last_good(ctx->config, app)) {
            restore_failed(ctx, app, "previous-release-missing", true);
            return;
        }
    } else if (!installer_current(ctx->config, app)) {
        restore_failed(ctx, app, "previous-release-changed", true);
        return;
    }

    u->attempts++;
    /* The durable trial already names the previous release. Allow its
     * first start even when DATA fails after the candidate was launched.
     * Further restarts have to wait for a durable budget.
     */
    if (!save(ctx, app) && (u->committed || u->attempts > 1)) {
        u->attempts--;
        return;
    }
    if (!supervisor_start_app(ctx->supervisor, app)) {
        retry_restore(ctx, app);
        return;
    }

    u->restoring = true;
    watch_instance(app, health_now() + app->updatePolicy.trialSec);
}

bool update_fault(StarterContext *ctx, App *app, const char *reason) {

    Update *u = &app->update;

    if (u->phase == UPDATE_OBSERVING && health_now() >= u->deadline) {
        finish(ctx, app, UPDATE_COMPLETED, NULL);
        return false;
    }
    if (u->phase == UPDATE_TRIAL || u->phase == UPDATE_OBSERVING) {
        rollback(ctx, app, reason);
        return true;
    }
    if (u->phase == UPDATE_ROLLBACK) {
        if (u->restoring) {
            retry_restore(ctx, app);
        }
        return true;
    }
    return false;
}

static void verify(StarterContext *ctx, App *app) {

    Update *u = &app->update;
    time_t now = health_now();
    bool ok = false;
    bool stalled = false;

    if (now && now == u->checked) {
        return;
    }

    u->checked = now;
    if (now && now < u->deadline && app->pid == u->pid &&
        app->generation == u->generation) {
        ok = healthy(ctx->config, app);
    }

    if (!now || health_now() >= u->deadline) {
        if (u->phase == UPDATE_TRIAL) {
            rollback(ctx, app, "trial-timeout");
            return;
        }

        stalled = readiness_local_stalled(ctx->readiness, app);
        if (stalled && u->attempts < u->restoreLimit) {
            retry_restore(ctx, app);
            return;
        }
        restore_failed(ctx, app, "previous-unverified", stalled);
        return;
    }

    if (!ok) {
        u->good = 0;
        return;
    }
    u->good++;
    if (u->good < GOOD_SAMPLES) {
        return;
    }
    if (u->phase == UPDATE_TRIAL) {
        if (app->updatePolicy.requireBackend && !sync_verified(u->id)) {
            return;
        }
        sync_end(u->id);
        commit(ctx, app);
    } else {
        finish(ctx, app, UPDATE_ROLLED_BACK, NULL);
    }
}

/* Return true while the update owns this instance's restart decisions. */
bool update_step(StarterContext *ctx, App *app) {

    Update *u = &app->update;
    char *version = NULL;

    if (u->dirty && !save(ctx, app)) {
        if (u->phase != UPDATE_ROLLBACK) {
            return false;
        }
        if (u->committed || (u->attempts && !u->restoring)) {
            return true;
        }
    }

    switch (u->phase) {
    case UPDATE_STAGING:
        if (!atomic_load(&app->stage->done)) {
            return false;
        }
        version = join_stage(app);
        activate(ctx, app, version);
        return true;

    case UPDATE_TRIAL:
        verify(ctx, app);
        return true;

    case UPDATE_ROLLBACK:
        if (u->restoring) {
            verify(ctx, app);
        } else {
            restore(ctx, app);
        }
        return true;

    case UPDATE_OBSERVING:
        if (health_now() >= u->deadline) {
            finish(ctx, app, UPDATE_COMPLETED, NULL);
        } else if (readiness_local_stalled(ctx->readiness, app)) {
            rollback(ctx, app, "local-stall");
            return true;
        }
        break;

    default:
        break;
    }
    return false;
}
