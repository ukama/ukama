/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "supervisor.h"
#include "health.h"
#include "space.h"
#include "app.h"
#include "installer.h"
#include "state_store.h"
#include "web_client.h"
#include "restart_policy.h"
#include "app_runtime.h"
#include "starterd.h"
#include "readiness.h"
#include "lifecycle_guard.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

#include "usys_log.h"

#define MAX_APP_RESTARTS 3

struct Supervisor {
    Config         *config;
    Space          *spaceList;
    ActionQueue    *queue;
    StarterContext *ctx;

    pthread_t       thread;
    pthread_mutex_t mu;
    pthread_cond_t  cv;

    bool running;
    bool bootDone;
    bool bootLaunchHealthy;
    bool lifecycleCheckedIn;
    bool lifecycleBootHealthy;
    bool applicationsStarted;
    LifecycleGateState lifecycleGate;
};

static void action_free(Action *a) {

    if (!a) {
        return;
    }

    free(a->space);
    free(a->name);
    free(a->tag);
    free(a->hub);
    free(a);
}

static void ready_touch(Config *config) {

    FILE *f = NULL;
    char *p = NULL;
    char *slash = NULL;

    if (!config || !config->readyFile) {
        return;
    }

    p = strdup(config->readyFile);
    if (!p) {
        return;
    }

    slash = strrchr(p, '/');
    if (slash) {
        *slash = '\0';
        mkdir(p, 0755);
    }
    free(p);

    f = fopen(config->readyFile, "w");
    if (f) {
        fputs("ready\n", f);
        fclose(f);
    }
}

static char* app_exec_path(Config *config, App *app) {

    char *p = NULL;

    if (!config || !app || !app->cmd) {
        return NULL;
    }

    if (app->cmd[0] == '/') {
        return strdup(app->cmd);
    }

    p = NULL;
    if (asprintf(&p, "%s/%s/%s/current/%s",
                 config->appsRoot,
                 app->space,
                 app->name,
                 app->cmd) < 0) {
        p = NULL;
    }

    return p;
}

static bool app_start(Supervisor *s, App *app) {

    char *execPath = NULL;
    bool ok = false;
    time_t now = 0;
    Config *config = NULL;

    execPath = NULL;
    ok = false;

    if (!s || !s->config || !app) {
        return false;
    }

    config = s->config;
    app->intentionallyStopped = false;

    execPath = app_exec_path(config, app);
    if (!execPath) {
        app->state  = APP_STATE_FAILED;
        app->reason = APP_REASON_START_FAILED;
        return false;
    }

    app->state  = APP_STATE_STARTING;
    app->reason = APP_REASON_STARTED;
    app->restartAt = 0;

    now = health_now();
    restart_policy_on_start(config, app, now);

    ok = app_runtime_start(config, app, execPath);
    if (!ok) {
        app->state  = APP_STATE_FAILED;
        app->reason = APP_REASON_START_FAILED;
    } else {
        app->state  = APP_STATE_RUNNING;
        app->reason = APP_REASON_NONE;
        if (s->ctx) {
            readiness_app_started(s->ctx->readiness, app);
        }
    }

    free(execPath);
    return ok;
}

static bool app_stop(Supervisor *s, App *app, AppReason reason) {

    bool ok = false;

    if (!s || !app) {
        return false;
    }

    readiness_app_exited(s->ctx->readiness, app);
    app->restartAt = 0;

    if (app->pid > 0 && app->pgid <= 0) {
        readiness_app_started(s->ctx->readiness, app);
        return false;
    }
    if (app->pid <= 0) {
        app->intentionallyStopped = reason == APP_REASON_TERMINATED;
        app->state = APP_STATE_STOPPED;
        app->reason = reason;
        return true;
    }

    app->state = APP_STATE_STOPPING;
    app->reason = reason;

    ok = app_runtime_stop(s->config, app);
    if (!ok) {
        app->state = APP_STATE_RUNNING;
        readiness_app_started(s->ctx->readiness, app);
        return false;
    }

    app->state = APP_STATE_STOPPED;
    app->intentionallyStopped = reason == APP_REASON_TERMINATED;
    if (app->lastExitSignal == SIGKILL) {
        app->reason = APP_REASON_KILLED;
    } else {
        app->reason = reason;
    }

    return ok;
}

static bool app_restart(Supervisor *s, App *app) {

    if (!s || !s->config || !app) {
        return false;
    }

    if (!app_stop(s, app, APP_REASON_RESTART)) {
        app->reason = APP_REASON_RESTART_FAILED;
        return false;
    }

    if (!app_start(s, app)) {
        app->state = APP_STATE_FAILED;
        app->reason = APP_REASON_RESTART_FAILED;
        return false;
    }

    return true;
}

static bool app_is_self(const App *app) {

    if (!app || !app->name) {
        return false;
    }

    return strcmp(app->name, STARTERD_SERVICE_NAME) == 0;
}

static void supervisor_stop_all_apps(Supervisor *s) {

    Space *sp = NULL;
    App *a = NULL;

    if (!s) {
        return;
    }

    sp = s->spaceList;
    while (sp) {
        a = sp->appList;
        while (a) {
            if (!app_is_self(a) &&
                (a->state == APP_STATE_RUNNING ||
                 a->state == APP_STATE_STARTING ||
                 a->state == APP_STATE_FAILED)) {
                usys_log_info("shutdown: stopping %s/%s", a->space, a->name);
                app_stop(s, a, APP_REASON_TERMINATED);
            }
            a = a->next;
        }
        sp = sp->next;
    }

    state_store_save(s->config, s->spaceList);
}

/* Charge only unplanned failures. Never start a second live instance. */
static bool repair_available(Supervisor *s, App *app) {

    restart_policy_on_exit(s->config, app, health_now());
    if (!app->healthEnabled || app->restartCount <= MAX_APP_RESTARTS) {
        return true;
    }

    if (app->recoverOnFailure) {
        app->recoveryRequested = true;
        app->restartAt = 0;
        health_request(&s->ctx->health, app->space, app->name);
        return false;
    }

    /* Ordinary services keep retrying on A at the capped backoff. */
    app->nextBackoffSec = s->config->restartMaxBackoffSec;
    return true;
}

static void schedule_restart(Supervisor *s, App *app) {

    time_t now = health_now();
    int delay = 0;

    readiness_app_exited(s->ctx->readiness, app);
    if (!repair_available(s, app)) {
        return;
    }

    delay = restart_policy_next_delay(s->config, app, now);
    app->restartAt = now + delay;
    usys_log_warn("app: %s/%s retry in %d sec", app->space, app->name, delay);
}

static void note_exit(Supervisor *s, App *app, int status) {

    app_runtime_note_exit(app, status);
    if (app->state == APP_STATE_STOPPING || app->state == APP_STATE_STOPPED) {
        app->restartAt = 0;
        app->state = APP_STATE_STOPPED;
        return;
    }

    if (app->lastExitCode || app->lastExitSignal) {
        app->state = APP_STATE_FAILED;
        app->reason = APP_REASON_CRASHED;
    } else {
        app->state = APP_STATE_STOPPED;
        app->reason = APP_REASON_EXITED;
    }

    schedule_restart(s, app);
    state_store_save(s->config, s->spaceList);
}

static void supervisor_reap(Supervisor *s) {

    int status = 0;
    pid_t pid = 0;
    Space *space = NULL;
    App *app = NULL;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (space = s->spaceList; space; space = space->next) {
            for (app = space->appList; app; app = app->next) {
                if (app->pid == pid) {
                    note_exit(s, app, status);
                    break;
                }
            }
        }
    }
}

static void restart_stalled(Supervisor *s, App *app) {

    ReadinessMonitor *monitor = s->ctx->readiness;

    if (app->restartAt > health_now() ||
        !readiness_local_stalled(monitor, app)) {
        return;
    }

    health_publish(&s->ctx->health, s->spaceList, false);
    if (!lifecycle_guard_begin(app)) {
        return;
    }

    /* The guard can take time. Discard faults cleared while waiting. */
    if (!readiness_local_stalled(monitor, app) || !repair_available(s, app)) {
        lifecycle_guard_end(app);
        return;
    }

    usys_log_warn("health: restarting stalled %s/%s", app->space, app->name);
    if (!app_restart(s, app) && !app->pid) {
        /* The failed launch is a new fault. Reserve the next retry. */
        schedule_restart(s, app);
    } else if (app->restartCount > MAX_APP_RESTARTS) {
        app->restartAt = health_now() + s->config->restartMaxBackoffSec;
    }
    lifecycle_guard_end(app);
    state_store_save(s->config, s->spaceList);
}

static void supervise_app(Supervisor *s, App *app) {

    if (app->intentionallyStopped || app->recoveryRequested) {
        return;
    }

    if (app->pid > 0) {
        if (app->healthEnabled && app->state == APP_STATE_RUNNING) {
            restart_stalled(s, app);
        }
        return;
    }

    if (!app->restartAt || health_now() < app->restartAt) {
        return;
    }

    app->restartAt = 0;
    usys_log_info("app: restarting %s/%s", app->space, app->name);
    if (!app_start(s, app)) {
        app->reason = APP_REASON_RESTART_FAILED;
        schedule_restart(s, app);
    }
    state_store_save(s->config, s->spaceList);
    health_progress();
}

static void supervisor_restart_due(Supervisor *s) {

    Space *space = NULL;
    App *app = NULL;

    for (space = s->spaceList; space; space = space->next) {
        for (app = space->appList; app; app = app->next) {
            supervise_app(s, app);
        }
    }
}

static bool app_skip_version_check(App *app) {

    if (!app || !app->name) {
        return false;
    }

    /* EMUs aren't version controlled - only for testing */
    if (strcmp(app->name, "controlleremu") == 0 ||
        strcmp(app->name, "switchemu") == 0) {
        return true;
    }

    return false;
}

static bool app_wait_commit(Config *config, App *app) {

    time_t start = 0;

    if (!config || !app) {
        return false;
    }

    start = health_now();
    while (true) {

        if (wc_app_ping(config, app)) {
            if (app_skip_version_check(app)) {
                return true;
            }

            if (wc_app_version_matches(config, app, app->tag)) {
                return true;
            }
        }

        health_progress();
        if (!start || health_now() - start >= config->commitTimeoutSec) {
            break;
        }

        usleep(200 * 1000);
    }

    return false;
}

static bool run_space(Supervisor *supervisor,
                      const char *spaceName) {

    Space *s = NULL;
    App   *a;
    bool  ok;
    bool  allOk;
    Config *config = NULL;

    if (!supervisor || !supervisor->config) {
        return false;
    }

    config = supervisor->config;
    s = space_find(supervisor->spaceList, spaceName);
    if (!s) {
        return true;
    }

    allOk = true;

    a = s->appList;
    while (a) {

        ok = installer_ensure_installed(config, a, NULL);
        health_progress();
        if (!ok) {
            allOk = false;

            if (a->installState == INSTALL_STATE_PENDING) {
                a->state = APP_STATE_STOPPED;
                a->reason = APP_REASON_PACKAGE_MISSING;

                usys_log_warn("space: install pending %s/%s",
                              a->space,
                              a->name);

                a = a->next;
                continue;
            }

            a->installState = INSTALL_STATE_FAILED;
            usys_log_error("space: install failed %s/%s", a->space, a->name);

            a = a->next;
            continue;
        }

        ok = installer_switch_current(config, a);
        if (!ok) {
            usys_log_error("space: switch failed %s/%s", a->space, a->name);
            allOk = false;

            a = a->next;
            continue;
        }

        ok = app_start(supervisor, a);
        if (!ok) {
            usys_log_error("space: start failed %s/%s", a->space, a->name);
            if (a->healthEnabled) {
                schedule_restart(supervisor, a);
            }
            allOk = false;

            a = a->next;
            continue;
        }

        a = a->next;
    }

    return allOk;
}

static bool update_self(Supervisor *s,
                        App *a,
                        const char *tag,
                        const char *hub) {

    char *oldTag = NULL;
    char *oldLastGood = NULL;

    if (!s || !s->config || !a || !tag) {
        return false;
    }

    oldTag = strdup(a->tag ? a->tag : "");
    oldLastGood = strdup(a->lastGoodTag ? a->lastGoodTag : "");
    if (!oldTag || !oldLastGood) {
        free(oldTag);
        free(oldLastGood);
        return false;
    }

    usys_log_info("self-update: %s/%s -> %s", a->space, a->name, tag);

    free(a->tag);
    a->tag = strdup(tag);
    if (!a->tag) {
        a->tag = oldTag;
        free(oldLastGood);
        return false;
    }

    if (!installer_ensure_installed(s->config, a, hub)) {
        usys_log_error("self-update: install failed %s/%s", a->space, a->name);
        free(a->tag);
        a->tag = oldTag;
        free(oldLastGood);
        return false;
    }

    if (!installer_switch_current(s->config, a)) {
        usys_log_error("self-update: switch failed %s/%s", a->space, a->name);
        free(a->tag);
        a->tag = oldTag;
        free(oldLastGood);
        return false;
    }

    free(a->lastGoodTag);
    a->lastGoodTag = strdup(a->tag);
    if (!a->lastGoodTag) {
        a->lastGoodTag = oldLastGood;
        free(oldTag);
        return false;
    }

    state_store_save(s->config, s->spaceList);

    if (s->ctx) {
        s->ctx->switchRequested = 1;
        s->ctx->exitCode = 77;
    }

    free(oldTag);
    free(oldLastGood);

    usys_log_info("self-update: staged successfully, switch requested");
    return true;
}

static bool perform_update(Supervisor *s,
                           const char *space,
                           const char *name,
                           const char *tag,
                           const char *hub) {

    App *a = NULL;
    char *oldTag = NULL;
    char *oldLastGood = NULL;

    if (!s || !space || !name || !tag) {
        return false;
    }

    a = app_find(s->spaceList, space, name);
    if (!a) {
        return false;
    }

    if (app_is_self(a)) {
        return update_self(s, a, tag, hub);
    }

    oldTag = strdup(a->tag ? a->tag : "");
    oldLastGood = strdup(a->lastGoodTag ? a->lastGoodTag : "");
    if (!oldTag || !oldLastGood) {
        free(oldTag);
        free(oldLastGood);
        return false;
    }

    usys_log_info("update: %s/%s -> %s", space, name, tag);

    if (!app_stop(s, a, APP_REASON_UPDATE)) {
        free(oldTag);
        free(oldLastGood);
        return false;
    }

    free(a->tag);
    a->tag = strdup(tag);
    if (!a->tag) {
        a->tag = oldTag;
        free(oldLastGood);
        return false;
    }

    if (!installer_ensure_installed(s->config, a, hub)) {
        usys_log_error("update: install failed %s/%s", space, name);
        free(a->tag);
        a->tag = oldTag;
        app_start(s, a);
        free(oldLastGood);
        return false;
    }

    if (!installer_switch_current(s->config, a)) {
        usys_log_error("update: switch failed %s/%s", space, name);
        free(a->tag);
        a->tag = oldTag;
        app_start(s, a);
        free(oldLastGood);
        return false;
    }

    if (!app_start(s, a)) {
        usys_log_error("update: start failed %s/%s", space, name);
        installer_revert_to_last_good(s->config, a);
        free(a->tag);
        a->tag = oldTag;
        app_start(s, a);
        free(oldLastGood);
        return false;
    }

    if (!app_wait_commit(s->config, a)) {
        usys_log_error("update: commit failed %s/%s auto-revert", space, name);
        if (!app_stop(s, a, APP_REASON_UPDATE)) {
            free(oldTag);
            free(oldLastGood);
            return false;
        }
        free(a->tag);
        a->tag = oldTag;
        installer_switch_current(s->config, a);
        app_start(s, a);
        free(oldLastGood);
        return false;
    }

    free(a->lastGoodTag);
    a->lastGoodTag = strdup(a->tag);

    state_store_save(s->config, s->spaceList);

    free(oldTag);
    free(oldLastGood);
    return true;
}

static bool update_one_app(Supervisor *s,
                           const char *space,
                           const char *name,
                           const char *tag,
                           const char *hub) {

    App *app = app_find(s->spaceList, space, name);
    bool ok = false;

    if (!app || !lifecycle_guard_begin(app)) {
        return false;
    }

    ok = perform_update(s, space, name, tag, hub);
    if (!ok && app->state == APP_STATE_FAILED && !app->pid &&
        !app->restartAt && !app->intentionallyStopped) {
        schedule_restart(s, app);
    }

    if (!s->ctx || !s->ctx->switchRequested) {
        lifecycle_guard_end(app);
    }

    return ok;
}

static void finish_guards(Supervisor *s) {

    Space *space = NULL;
    App *app = NULL;

    if (!s->applicationsStarted || (s->ctx && s->ctx->switchRequested)) {
        return;
    }

    for (space = s->spaceList; space != NULL; space = space->next) {
        for (app = space->appList; app != NULL; app = app->next) {
            lifecycle_guard_end(app);
            if (app->lifecycleGuard) {
                health_progress();
            }
        }
    }
}

static bool update_app(Supervisor *s,
                       const char *space,
                       const char *name,
                       const char *tag,
                       const char *hub) {

    Space *sp =  NULL;
    bool matched = false;
    bool ok = false;

    if (!s || !name || !tag) {
        return false;
    }

    if (space) {
        return update_one_app(s, space, name, tag, hub);
    }

    matched = false;
    ok = true;

    sp = s->spaceList;
    while (sp) {
        if (sp->name && app_find(s->spaceList, sp->name, name)) {
            matched = true;
            if (!update_one_app(s, sp->name, name, tag, hub)) {
                ok = false;
            }
        }
        sp = sp->next;
    }

    if (!matched) {
        usys_log_error("update: app not found in any space: %s", name);
        return false;
    }

    return ok;
}

static void run_all_spaces(Supervisor *s) {

    Space *space = NULL;

    if (!s || s->applicationsStarted) {
        return;
    }

    space = s->spaceList;
    while (space) {
        if (strcmp(space->name, s->config->bootSpace) != 0) {
            run_space(s, space->name);
        }
        space = space->next;
    }

    s->applicationsStarted = true;
    if (s->ctx) {
        s->ctx->bootCompleted = 1;
    }
    usys_log_info("lifecycle: startup gate released");
}

static const char *lifecycle_gate_str(LifecycleGateState state) {

    switch (state) {
    case LIFECYCLE_GATE_WAITING: return "waiting";
    case LIFECYCLE_GATE_OPEN:    return "open";
    case LIFECYCLE_GATE_FAULTY:  return "faulty";
    default:                     return "unavailable";
    }
}

static void drive_lifecycle_gate(Supervisor *s) {

    LifecycleGateState state = LIFECYCLE_GATE_UNAVAILABLE;
    NodeReadinessState bootState = NODE_READINESS_PENDING;
    bool bootHealthy = false;
    bool bootResultAvailable = false;
    char bootReason[STARTERD_READY_REASON_LEN] = {0};

    if (!s || !s->bootDone || s->applicationsStarted) {
        return;
    }
    if (s->ctx && s->ctx->switchRequested) {
        return;
    }

    bootState = readiness_get_boot(s->ctx ? s->ctx->readiness : NULL,
                                   bootReason,
                                   sizeof(bootReason));
    bootHealthy = false;
    bootResultAvailable = false;

    if (!s->bootLaunchHealthy || bootState == NODE_READINESS_FAULTY) {
        bootResultAvailable = true;
    } else if (bootState == NODE_READINESS_READY) {
        bootHealthy = true;
        bootResultAvailable = true;
    }

    if (bootResultAvailable &&
        (!s->lifecycleCheckedIn ||
         s->lifecycleBootHealthy != bootHealthy)) {
        if (!wc_lifecycle_check_in(s->config, bootHealthy)) {
            if (s->lifecycleGate != LIFECYCLE_GATE_UNAVAILABLE) {
                s->lifecycleGate = LIFECYCLE_GATE_UNAVAILABLE;
                usys_log_warn("lifecycle: check-in unavailable");
            }
            return;
        }

        s->lifecycleCheckedIn = true;
        s->lifecycleBootHealthy = bootHealthy;
        usys_log_info("lifecycle: check-in accepted boot=%s",
                      bootHealthy ? "ready" : "degraded");
        if (!bootHealthy) {
            usys_log_warn("boot: degraded: %s", bootReason);
        }
    }

    if (!s->lifecycleCheckedIn) {
        /* Local contact is independent of a remote readiness decision. */
        s->lifecycleGate = wc_lifecycle_gate(s->config);
        return;
    }

    if (s->ctx && s->ctx->updateInProgress) {
        return;
    }

    state = wc_lifecycle_gate(s->config);
    if (state != s->lifecycleGate) {
        s->lifecycleGate = state;
        if (state == LIFECYCLE_GATE_FAULTY) {
            usys_log_error("lifecycle: startup gate faulty");
        } else {
            usys_log_info("lifecycle: startup gate %s",
                          lifecycle_gate_str(state));
        }
    }

    if (state == LIFECYCLE_GATE_OPEN) {
        health_publish(&s->ctx->health, s->spaceList, false);
        run_all_spaces(s);
    }
}

/* Local boot is separate from whether the backend is reachable. */
static bool local_boot_complete(Supervisor *s) {

    StarterContext *ctx = s->ctx;
    Space *space = NULL;
    App *app = NULL;
    bool trial = false;
    bool boot = false;
    bool observed = false;

    if (!s->bootDone || ctx->updateInProgress || ctx->switchRequested ||
        ctx->terminateRequested || ctx->restartRequested) {
        return false;
    }

    if (!s->applicationsStarted &&
        s->lifecycleGate == LIFECYCLE_GATE_UNAVAILABLE) {
        return false;
    }
    /* The aggregate gate may report a remote fault. In that case
     * require local evidence from the boot space before confirming A.
     */
    if (s->lifecycleGate == LIFECYCLE_GATE_FAULTY &&
        !s->bootLaunchHealthy) {
        return false;
    }

    trial = health_trial(&ctx->health);
    if (trial && (!s->applicationsStarted || !s->bootLaunchHealthy)) {
        return false;
    }

    for (space = s->spaceList; space; space = space->next) {
        boot = !strcmp(space->name, s->config->bootSpace);
        if (!trial && !boot && !s->applicationsStarted) {
            continue;
        }
        for (app = space->appList; app; app = app->next) {
            if (boot && app->pid > 0 &&
                readiness_local_alive(ctx->readiness, app, false)) {
                observed = true;
            }
            if (!app->recoverOnFailure) {
                continue;
            }
            if (!trial && (app->intentionallyStopped ||
                           app->installState == INSTALL_STATE_PENDING)) {
                continue;
            }
            if (app->state != APP_STATE_RUNNING || app->pid <= 0 ||
                !readiness_local_alive(ctx->readiness, app, trial)) {
                return false;
            }
        }
    }

    return s->lifecycleGate != LIFECYCLE_GATE_FAULTY || observed;
}

static void run_action(Supervisor *s, Action *action) {

    StarterContext *ctx = s->ctx;
    App *app = NULL;

    switch (action->type) {
    case ACTION_RUN_BOOT:
        s->bootLaunchHealthy = run_space(s, s->config->bootSpace);
        if (!s->bootLaunchHealthy) {
            usys_log_warn("boot: one or more apps failed to launch");
        }
        s->bootDone = true;
        readiness_boot_started(ctx->readiness);
        ready_touch(s->config);
        state_store_save(s->config, s->spaceList);
        break;

    case ACTION_RUN_ALL:
        run_all_spaces(s);
        break;

    case ACTION_TERMINATE_APP:
        app = app_find(s->spaceList, action->space, action->name);
        if (app && lifecycle_guard_begin(app)) {
            usys_log_info("terminate: %s/%s", app->space, app->name);
            app_stop(s, app, APP_REASON_TERMINATED);
            lifecycle_guard_end(app);
            state_store_save(s->config, s->spaceList);
        }
        ctx->terminateRequested = false;
        break;

    case ACTION_RESTART_APP:
        app = app_find(s->spaceList, action->space, action->name);
        if (!app || !lifecycle_guard_begin(app)) {
            usys_log_error("restart: unavailable %s/%s",
                           action->space, action->name);
        } else if (!app_restart(s, app)) {
            if (!app->pid) {
                schedule_restart(s, app);
            }
            usys_log_error("restart: failed %s/%s",
                           action->space, action->name);
        } else {
            usys_log_info("restart: completed %s/%s", app->space, app->name);
        }
        state_store_save(s->config, s->spaceList);
        if (app) {
            lifecycle_guard_end(app);
        }
        ctx->restartRequested = false;
        break;

    case ACTION_UPDATE_APP:
        if (!update_app(s, action->space, action->name,
                        action->tag, action->hub)) {
            usys_log_error("update: failed %s -> %s",
                           action->name, action->tag);
        }
        ctx->updateInProgress = false;
        break;

    default:
        break;
    }
}

static void *supervisor_thread(void *arg) {

    Supervisor *s = arg;
    Health *health = &s->ctx->health;
    Action *action = NULL;
    struct timespec deadline = {0};
    bool completed = false;

    health_bind(health);
    pthread_mutex_lock(&s->mu);
    while (s->running) {
        action = actions_dequeue(s->queue);
        pthread_mutex_unlock(&s->mu);

        supervisor_reap(s);
        if (action) {
            health_publish(health, s->spaceList, false);
            run_action(s, action);
            action_free(action);
        } else {
            supervisor_restart_due(s);
            drive_lifecycle_gate(s);
            finish_guards(s);
        }

        completed = local_boot_complete(s);
        health_publish(health, s->spaceList, completed);
        pthread_mutex_lock(&s->mu);
        if (!s->running || s->queue->head) {
            continue;
        }
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec++;
        pthread_cond_timedwait(&s->cv, &s->mu, &deadline);
    }
    pthread_mutex_unlock(&s->mu);

    return NULL;
}

Supervisor* supervisor_start(Config *config,
                             Space *spaceList,
                             ActionQueue *queue,
                             StarterContext *ctx) {

    Supervisor *s = NULL;
    pthread_condattr_t attr = {0};

    if (!config || !spaceList || !queue || !ctx) {
        return NULL;
    }

    s = calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }

    s->config = config;
    s->spaceList = spaceList;
    s->queue = queue;
    s->ctx = ctx;

    if (!health_init(&ctx->health, spaceList)) {
        free(s);
        return NULL;
    }
    pthread_mutex_init(&s->mu, NULL);
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&s->cv, &attr);
    pthread_condattr_destroy(&attr);

    s->running = true;
    s->bootDone = false;
    s->bootLaunchHealthy = false;
    s->lifecycleCheckedIn = false;
    s->lifecycleBootHealthy = false;
    s->applicationsStarted = false;
    s->lifecycleGate = LIFECYCLE_GATE_UNAVAILABLE;

    if (pthread_create(&s->thread, NULL, supervisor_thread, s) != 0) {
        pthread_mutex_destroy(&s->mu);
        pthread_cond_destroy(&s->cv);
        health_destroy(&ctx->health);
        free(s);
        return NULL;
    }

    return s;
}

void supervisor_stop(Supervisor *s) {

    if (!s) {
        return;
    }

    pthread_mutex_lock(&s->mu);
    s->running = false;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);

    pthread_join(s->thread, NULL);

    supervisor_stop_all_apps(s);
    health_destroy(&s->ctx->health);

    pthread_mutex_destroy(&s->mu);
    pthread_cond_destroy(&s->cv);

    free(s);
}

bool supervisor_submit(Supervisor *s, Action *action) {

    StarterContext *ctx = NULL;
    bool accepted = false;

    if (!s || !action) {
        return false;
    }

    ctx = s->ctx;
    pthread_mutex_lock(&s->mu);
    if (s->running && !ctx->switchRequested && !ctx->updateInProgress &&
        !ctx->terminateRequested && !ctx->restartRequested) {
        accepted = actions_enqueue(s->queue, action);
    }
    if (accepted) {
        ctx->updateInProgress = action->type == ACTION_UPDATE_APP;
        ctx->terminateRequested = action->type == ACTION_TERMINATE_APP;
        ctx->restartRequested = action->type == ACTION_RESTART_APP;
        pthread_cond_signal(&s->cv);
    }
    pthread_mutex_unlock(&s->mu);

    return accepted;
}
