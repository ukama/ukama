/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "health.h"
#include "readiness.h"
#include "starterd.h"
#include "web_client.h"

#include "usys_log.h"
#include "usys_services.h"

#define LOCAL_GRACE_SEC 15

struct ReadinessMonitor {
    Config *config;
    Space *spaceList;
    StarterContext *ctx;

    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool running;
    bool rescan;
    bool enabled;
    bool bootEnabled;
    bool bootStarted;

    NodeReadinessState state;
    time_t readinessDeadline;
    char reason[STARTERD_READY_REASON_LEN];

    NodeReadinessState bootState;
    time_t bootDeadline;
    char bootReason[STARTERD_READY_REASON_LEN];

    bool meshKnown;
    bool meshConnected;
    time_t meshCheckedAt;
    char meshReason[STARTERD_READY_REASON_LEN];
};

static const char *app_readiness_str(AppReadinessState state) {

    switch (state) {
    case APP_READINESS_IGNORED: return "ignored";
    case APP_READINESS_PENDING: return "pending";
    case APP_READINESS_READY:   return "ready";
    case APP_READINESS_FAULTY:  return "faulty";
    default:                    return "unknown";
    }
}

static const char *node_readiness_str(NodeReadinessState state) {

    switch (state) {
    case NODE_READINESS_PENDING: return "pending";
    case NODE_READINESS_READY:   return "ready";
    case NODE_READINESS_FAULTY:  return "faulty";
    default:                     return "unknown";
    }
}

static bool app_is_mesh(const App *app) {

    if (!app || !app->service) {
        return false;
    }

    return strcmp(app->service, SERVICE_MESH) == 0;
}

static void copy_reason(char *dst, size_t size, const char *reason) {

    if (!dst || size == 0) {
        return;
    }

    snprintf(dst, size, "%s", (reason && *reason) ? reason : "none");
}

static void app_set_pending(App *app,
                            int status,
                            const char *reason,
                            time_t now) {

    if (app->readinessState != APP_READINESS_PENDING) {
        app->readinessSince = now;
    }

    app->readinessState = APP_READINESS_PENDING;
    app->readinessHttpStatus = status;
    app->readinessCheckedAt = now;
    copy_reason(app->readinessReason,
                sizeof(app->readinessReason),
                reason);
}

/* Faster startup polls must not spend the runtime failure budget early. */
static void local_update(App *app, LocalState local) {

    time_t now = health_now();

    app->localChecked = now;
    if (!app->health.enabled) {
        return;
    }

    app->localAlive = local == LOCAL_ALIVE;
    if (local != LOCAL_UNREACHABLE) {
        app->localMisses = 0;
        return;
    }

    if (now - app->localStart < LOCAL_GRACE_SEC ||
        app->localMisses >= app->health.failureThreshold) {
        return;
    }
    if (app->localMisses && now - app->lastMiss < app->health.intervalSec) {
        return;
    }

    app->lastMiss = now;
    app->localMisses++;
}

static void app_update(ReadinessMonitor *monitor,
                       App *app,
                       const AppReadyResponse *result,
                       bool responded,
                       LocalState local,
                       uint32_t generation,
                       time_t now) {

    pthread_mutex_lock(&monitor->mutex);

    if (app->readinessGeneration != generation) {
        pthread_mutex_unlock(&monitor->mutex);
        return;
    }

    local_update(app, local);
    if (local == LOCAL_ALIVE &&
        (!app->readinessRequired || (result->status == 200 && result->ready))) {
        app->initialProbe = false;
    }
    if (!app->readinessRequired) {
        pthread_mutex_unlock(&monitor->mutex);
        return;
    }

    if (!responded) {
        app_set_pending(app,
                        0,
                        "ready endpoint unavailable",
                        now);
    } else if (result->status == 200 && result->ready) {
        if (app->readinessState != APP_READINESS_READY) {
            app->readinessSince = now;
        }
        app->readinessState = APP_READINESS_READY;
        app->readinessHttpStatus = result->status;
        app->readinessCheckedAt = now;
        copy_reason(app->readinessReason,
                    sizeof(app->readinessReason),
                    result->reason);
    } else if (result->status == 503) {
        if (app->readinessState != APP_READINESS_FAULTY) {
            app->readinessSince = now;
        }
        app->readinessState = APP_READINESS_FAULTY;
        app->readinessHttpStatus = result->status;
        app->readinessCheckedAt = now;
        copy_reason(app->readinessReason,
                    sizeof(app->readinessReason),
                    result->reason);
    } else {
        app_set_pending(app,
                        result->status,
                        result->reason,
                        now);
    }

    snprintf(app->readinessRequestId,
             sizeof(app->readinessRequestId),
             "%s",
             responded ? result->requestId : "");

    pthread_mutex_unlock(&monitor->mutex);
}

static void aggregate_boot(ReadinessMonitor *monitor) {

    Space *space = NULL;
    App *app = NULL;
    App *pendingApp = NULL;
    NodeReadinessState state = NODE_READINESS_PENDING;
    const char *reason = NULL;
    char appReason[STARTERD_READY_REASON_LEN] = {0};
    time_t now = 0;

    state = NODE_READINESS_READY;
    reason = "ready";
    appReason[0] = '\0';
    pendingApp = NULL;
    now = health_now();

    pthread_mutex_lock(&monitor->mutex);

    if (!monitor->bootStarted) {
        state = NODE_READINESS_PENDING;
        reason = "starterd is starting boot applications";
        monitor->bootDeadline = 0;
    } else if (monitor->bootEnabled) {
        space = space_find(monitor->spaceList,
                           monitor->config->bootSpace);
        app = space ? space->appList : NULL;

        while (app && state != NODE_READINESS_FAULTY) {
            if (!app->readinessRequired) {
                app = app->next;
                continue;
            }

            if (app->readinessState == APP_READINESS_FAULTY) {
                state = NODE_READINESS_FAULTY;
                snprintf(appReason,
                         sizeof(appReason),
                         "%.48s: %.140s",
                         app->name,
                         app->readinessReason);
                reason = appReason;
                break;
            }

            if (app->readinessState != APP_READINESS_READY &&
                state == NODE_READINESS_READY) {
                state = NODE_READINESS_PENDING;
                pendingApp = app;
                snprintf(appReason,
                         sizeof(appReason),
                         "%.48s: %.140s",
                         app->name,
                         app->readinessReason);
                reason = appReason;
            }

            app = app->next;
        }

        if (state == NODE_READINESS_READY ||
            state == NODE_READINESS_FAULTY) {
            monitor->bootDeadline = 0;
        } else {
            if (monitor->bootDeadline == 0) {
                monitor->bootDeadline =
                    now + monitor->config->readyTimeoutSec;
            }

            if (now >= monitor->bootDeadline) {
                state = NODE_READINESS_FAULTY;
                snprintf(appReason,
                         sizeof(appReason),
                         "%.48s: readiness timeout after %d seconds",
                         pendingApp ? pendingApp->name : "app",
                         monitor->config->readyTimeoutSec);
                reason = appReason;
            }
        }
    } else {
        monitor->bootDeadline = 0;
    }

    monitor->bootState = state;
    copy_reason(monitor->bootReason,
                sizeof(monitor->bootReason),
                reason);
    pthread_mutex_unlock(&monitor->mutex);
}

static void aggregate(ReadinessMonitor *monitor) {

    Space *space = NULL;
    App *app = NULL;
    NodeReadinessState state = NODE_READINESS_PENDING;
    const char *reason = NULL;
    char appReason[STARTERD_READY_REASON_LEN] = {0};
    App *pendingApp = NULL;
    time_t now = 0;

    state = NODE_READINESS_READY;
    reason = "ready";
    appReason[0] = '\0';
    pendingApp = NULL;
    now = health_now();

    pthread_mutex_lock(&monitor->mutex);

    if (!monitor->ctx->bootCompleted) {
        state = NODE_READINESS_PENDING;
        reason = "starterd is starting applications";
        monitor->readinessDeadline = 0;
    } else if (monitor->enabled) {
        space = monitor->spaceList;
        while (space && state != NODE_READINESS_FAULTY) {
            app = space->appList;
            while (app) {
                if (!app->readinessRequired) {
                    app = app->next;
                    continue;
                }

                if (app->readinessState == APP_READINESS_FAULTY) {
                    state = NODE_READINESS_FAULTY;
                    snprintf(appReason,
                             sizeof(appReason),
                             "%.48s: %.140s",
                             app->name,
                             app->readinessReason);
                    reason = appReason;
                    break;
                }

                if (app->readinessState != APP_READINESS_READY &&
                    state == NODE_READINESS_READY) {
                    state = NODE_READINESS_PENDING;
                    pendingApp = app;
                    snprintf(appReason,
                             sizeof(appReason),
                             "%.48s: %.140s",
                             app->name,
                             app->readinessReason);
                    reason = appReason;
                }
                app = app->next;
            }
            space = space->next;
        }

        if (state == NODE_READINESS_READY ||
            state == NODE_READINESS_FAULTY) {
            monitor->readinessDeadline = 0;
        } else {
            if (monitor->readinessDeadline == 0) {
                monitor->readinessDeadline =
                    now + monitor->config->readyTimeoutSec;
            }

            if (now >= monitor->readinessDeadline) {
                state = NODE_READINESS_FAULTY;
                snprintf(appReason,
                         sizeof(appReason),
                         "%.48s: readiness timeout after %d seconds",
                         pendingApp ? pendingApp->name : "app",
                         monitor->config->readyTimeoutSec);
                reason = appReason;
            }
        }
    }

    monitor->state = state;
    copy_reason(monitor->reason, sizeof(monitor->reason), reason);
    pthread_mutex_unlock(&monitor->mutex);
}

/* Keep the normal startup cadence until a slow service first responds. */
static int poll_interval(ReadinessMonitor *monitor, App *app) {

    int normal = monitor->config->readyPollSec;
    int interval = app->health.intervalSec;

    if (!app->health.enabled) {
        return normal;
    }
    if (interval > normal && app->initialProbe &&
        health_now() - app->localStart < monitor->config->readyTimeoutSec) {
        return normal;
    }
    return interval;
}

/* Poll outside the lock. A stop or restart invalidates this generation. */
static time_t poll_one(ReadinessMonitor *monitor, App *app) {

    AppReadyResponse result = {0};
    uint32_t generation = 0;
    bool responded = false;
    LocalState local = LOCAL_UNKNOWN;
    time_t checked = 0;
    int interval = 0;

    pthread_mutex_lock(&monitor->mutex);
    generation = app->readinessGeneration;
    checked = app->localChecked;
    interval = poll_interval(monitor, app);
    pthread_mutex_unlock(&monitor->mutex);
    if (!generation) {
        return 0;
    }

    if (checked && health_now() - checked < interval) {
        return checked + interval;
    }

    if (app->readinessRequired) {
        responded = wc_app_ready(monitor->config, app, &result);
    }

    /* A pending or degraded service can still be locally responsive. */
    if (responded) {
        local = LOCAL_ALIVE;
    } else if (app->health.enabled) {
        local = wc_app_local(monitor->config, app);
        if (result.status && local == LOCAL_UNREACHABLE) {
            local = LOCAL_UNKNOWN;
        }
    }

    app_update(monitor, app, &result, responded, local, generation, time(NULL));
    return health_now() + interval;
}

static time_t poll_apps(ReadinessMonitor *monitor) {

    Space *space = NULL;
    App *app = NULL;
    bool bootStarted = false;
    time_t next = 0;
    time_t due = 0;

    pthread_mutex_lock(&monitor->mutex);
    bootStarted = monitor->bootStarted;
    monitor->rescan = false;
    pthread_mutex_unlock(&monitor->mutex);

    if (!bootStarted && !monitor->ctx->bootCompleted) {
        return 0;
    }

    /* Launch signals can arrive before bootCompleted. A nonzero generation
     * identifies an app the supervisor has already started.
     */
    for (space = monitor->spaceList; space; space = space->next) {
        for (app = space->appList; app; app = app->next) {
            if (!app->readinessRequired && !app->health.enabled) {
                continue;
            }
            due = poll_one(monitor, app);
            if (due && (!next || due < next)) {
                next = due;
            }
        }
    }
    return next;
}

static void poll_mesh(ReadinessMonitor *monitor) {

    Space *space = NULL;
    App *app = NULL;
    bool connected = false;
    bool known = false;
    char reason[STARTERD_READY_REASON_LEN] = {0};

    known = false;
    connected = false;
    snprintf(reason, sizeof(reason), "meshd is not in the manifest");

    space = monitor->spaceList;
    while (space && !known) {
        app = space->appList;
        while (app) {
            if (app_is_mesh(app)) {
                known = wc_mesh_status(monitor->config,
                                       app,
                                       &connected,
                                       reason,
                                       sizeof(reason));
                if (!known) {
                    snprintf(reason,
                             sizeof(reason),
                             "meshd status unavailable");
                }
                break;
            }
            app = app->next;
        }
        space = space->next;
    }

    pthread_mutex_lock(&monitor->mutex);
    monitor->meshKnown = known;
    monitor->meshConnected = connected;
    monitor->meshCheckedAt = time(NULL);
    copy_reason(monitor->meshReason,
                sizeof(monitor->meshReason),
                reason);
    pthread_mutex_unlock(&monitor->mutex);
}

static bool wait_for_next_poll(ReadinessMonitor *monitor, time_t next) {

    struct timespec deadline = {0};
    bool running = false;

    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec = next;

    /* A generation may have changed while a probe was in flight. */
    pthread_mutex_lock(&monitor->mutex);
    if (monitor->running && !monitor->rescan) {
        pthread_cond_timedwait(&monitor->condition,
                               &monitor->mutex,
                               &deadline);
    }
    running = monitor->running;
    pthread_mutex_unlock(&monitor->mutex);

    return running;
}

static void *readiness_thread(void *arg) {

    ReadinessMonitor *monitor = arg;
    time_t next = 0;
    time_t meshDue = 0;

    do {
        next = poll_apps(monitor);
        aggregate_boot(monitor);
        if (health_now() >= meshDue) {
            poll_mesh(monitor);
            meshDue = health_now() + monitor->config->readyPollSec;
        }
        if (!next || meshDue < next) {
            next = meshDue;
        }
        aggregate(monitor);
    } while (wait_for_next_poll(monitor, next));

    return NULL;
}

static bool init_condition(ReadinessMonitor *monitor) {

    pthread_condattr_t attr = {0};
    int rc = 0;

    if (pthread_condattr_init(&attr)) {
        return false;
    }
    rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (!rc) {
        rc = pthread_cond_init(&monitor->condition, &attr);
    }
    pthread_condattr_destroy(&attr);
    return rc == 0;
}

ReadinessMonitor *readiness_start(Config *config,
                                  Space *spaceList,
                                  StarterContext *ctx) {

    ReadinessMonitor *monitor = NULL;
    Space *space = NULL;
    App *app = NULL;

    if (!config || !spaceList || !ctx) {
        return NULL;
    }

    monitor = calloc(1, sizeof(*monitor));
    if (!monitor) {
        return NULL;
    }

    monitor->config = config;
    monitor->spaceList = spaceList;
    monitor->ctx = ctx;
    monitor->state = NODE_READINESS_PENDING;
    monitor->bootState = NODE_READINESS_PENDING;
    monitor->running = true;
    copy_reason(monitor->reason,
                sizeof(monitor->reason),
                "starterd is starting applications");
    copy_reason(monitor->bootReason,
                sizeof(monitor->bootReason),
                "starterd is starting boot applications");
    copy_reason(monitor->meshReason,
                sizeof(monitor->meshReason),
                "meshd status unavailable");

    space = spaceList;
    while (space) {
        app = space->appList;
        while (app) {
            if (app->readinessRequired) {
                monitor->enabled = true;
                if (strcmp(space->name, config->bootSpace) == 0) {
                    monitor->bootEnabled = true;
                }
            }
            app = app->next;
        }
        space = space->next;
    }

    if (pthread_mutex_init(&monitor->mutex, NULL)) {
        free(monitor);
        return NULL;
    }
    if (!init_condition(monitor)) {
        pthread_mutex_destroy(&monitor->mutex);
        free(monitor);
        return NULL;
    }

    if (pthread_create(&monitor->thread,
                       NULL,
                       readiness_thread,
                       monitor) != 0) {
        pthread_cond_destroy(&monitor->condition);
        pthread_mutex_destroy(&monitor->mutex);
        free(monitor);
        return NULL;
    }

    usys_log_info("readiness: monitor %s, timeout=%d sec poll=%d sec",
                  monitor->enabled ? "enabled" : "dormant",
                  config->readyTimeoutSec,
                  config->readyPollSec);
    return monitor;
}

void readiness_stop(ReadinessMonitor *monitor) {

    if (!monitor) {
        return;
    }

    pthread_mutex_lock(&monitor->mutex);
    monitor->running = false;
    pthread_cond_signal(&monitor->condition);
    pthread_mutex_unlock(&monitor->mutex);

    pthread_join(monitor->thread, NULL);
    pthread_cond_destroy(&monitor->condition);
    pthread_mutex_destroy(&monitor->mutex);
    free(monitor);
}

NodeReadinessState readiness_get(ReadinessMonitor *monitor,
                                 char *reason,
                                 size_t reasonSize) {

    NodeReadinessState state = NODE_READINESS_PENDING;

    if (!monitor) {
        copy_reason(reason, reasonSize, "readiness monitor unavailable");
        return NODE_READINESS_FAULTY;
    }

    pthread_mutex_lock(&monitor->mutex);
    state = monitor->state;
    copy_reason(reason, reasonSize, monitor->reason);
    pthread_mutex_unlock(&monitor->mutex);

    return state;
}

NodeReadinessState readiness_get_boot(ReadinessMonitor *monitor,
                                      char *reason,
                                      size_t reasonSize) {

    NodeReadinessState state = NODE_READINESS_PENDING;

    if (!monitor) {
        copy_reason(reason, reasonSize, "readiness monitor unavailable");
        return NODE_READINESS_FAULTY;
    }

    pthread_mutex_lock(&monitor->mutex);
    state = monitor->bootState;
    copy_reason(reason, reasonSize, monitor->bootReason);
    pthread_mutex_unlock(&monitor->mutex);

    return state;
}

void readiness_boot_started(ReadinessMonitor *monitor) {

    if (!monitor) {
        return;
    }

    pthread_mutex_lock(&monitor->mutex);
    monitor->bootStarted = true;
    monitor->bootDeadline = 0;
    monitor->rescan = true;
    pthread_cond_signal(&monitor->condition);
    pthread_mutex_unlock(&monitor->mutex);
}

void readiness_app_started(ReadinessMonitor *monitor, App *app) {

    if (!monitor || !app) {
        return;
    }

    pthread_mutex_lock(&monitor->mutex);
    app->readinessGeneration = app->generation;
    monitor->rescan = true;
    app->initialProbe = true;
    app->localStart = health_now();
    app->localChecked = 0;
    app->localAlive = false;
    app->localMisses = 0;
    if (app->readinessRequired) {
        app_set_pending(app, 0, "waiting for startup", time(NULL));
        app->readinessRequestId[0] = '\0';
    }
    pthread_cond_signal(&monitor->condition);
    pthread_mutex_unlock(&monitor->mutex);
}

static bool local_fresh(App *app) {

    time_t age = health_now() - app->localChecked;
    time_t limit = 3L * app->health.intervalSec;

    if (limit < 30) {
        limit = 30;
    }

    return app->health.enabled && app->readinessGeneration &&
           app->localChecked &&
           age >= 0 && age <= limit;
}

bool readiness_local_alive(ReadinessMonitor *monitor, App *app, bool trial) {

    bool alive = false;

    if (!monitor) {
        return false;
    }
    pthread_mutex_lock(&monitor->mutex);
    alive = app->localAlive && local_fresh(app);
    if (trial && app->readinessRequired &&
        app->readinessState != APP_READINESS_READY) {
        alive = false;
    }
    pthread_mutex_unlock(&monitor->mutex);
    return alive;
}

bool readiness_local_stalled(ReadinessMonitor *monitor, App *app) {

    bool stalled = false;

    if (!monitor) {
        return false;
    }
    pthread_mutex_lock(&monitor->mutex);
    stalled = app->localMisses >= app->health.failureThreshold &&
              local_fresh(app);
    pthread_mutex_unlock(&monitor->mutex);
    return stalled;
}

void readiness_app_exited(ReadinessMonitor *monitor, App *app) {

    time_t now = time(NULL);

    if (!monitor || !app) {
        return;
    }

    pthread_mutex_lock(&monitor->mutex);
    app->readinessGeneration = 0;
    app->localChecked = 0;
    app->localAlive = false;
    app->localMisses = 0;
    if (!app->readinessRequired) {
        pthread_mutex_unlock(&monitor->mutex);
        return;
    }
    if (app->readinessState != APP_READINESS_FAULTY) {
        app->readinessSince = now;
    }
    app->readinessState = APP_READINESS_FAULTY;
    app->readinessHttpStatus = 0;
    app->readinessCheckedAt = now;
    copy_reason(app->readinessReason,
                sizeof(app->readinessReason),
                "application exited; restart pending");
    app->readinessRequestId[0] = '\0';
    monitor->rescan = true;
    pthread_cond_signal(&monitor->condition);
    pthread_mutex_unlock(&monitor->mutex);
}

json_t *readiness_status_json(ReadinessMonitor *monitor) {

    json_t *root = NULL;
    json_t *apps = NULL;
    json_t *entry = NULL;
    Space *space = NULL;
    App *app = NULL;
    time_t deadline = 0;

    root = json_object();
    apps = json_array();
    if (!root || !apps) {
        json_decref(root);
        json_decref(apps);
        return NULL;
    }

    if (!monitor) {
        json_object_set_new(root, "enabled", json_false());
        json_object_set_new(root, "state", json_string("faulty"));
        json_object_set_new(root,
                            "reason",
                            json_string("readiness monitor unavailable"));
        json_object_set_new(root, "apps", apps);
        return root;
    }

    pthread_mutex_lock(&monitor->mutex);

    json_object_set_new(root,
                        "enabled",
                        json_boolean(monitor->enabled));
    json_object_set_new(root,
                        "state",
                        json_string(node_readiness_str(monitor->state)));
    json_object_set_new(root,
                        "reason",
                        json_string(monitor->reason));
    json_object_set_new(root,
                        "timeoutSec",
                        json_integer(monitor->config->readyTimeoutSec));
    /* The public deadline is a wall-clock timestamp. */
    if (monitor->readinessDeadline) {
        deadline = time(NULL) + (monitor->readinessDeadline - health_now());
    }
    json_object_set_new(root, "deadline",
                        deadline ? json_integer(deadline) : json_null());
    space = monitor->spaceList;
    while (space) {
        app = space->appList;
        while (app) {
            if (!app->readinessRequired) {
                app = app->next;
                continue;
            }

            entry = json_object();
            json_object_set_new(entry,
                                "space",
                                json_string(app->space));
            json_object_set_new(entry,
                                "name",
                                json_string(app->name));
            json_object_set_new(entry,
                                "service",
                                json_string(app->service));
            json_object_set_new(entry,
                                "state",
                                json_string(app_readiness_str(
                                    app->readinessState)));
            json_object_set_new(entry,
                                "httpStatus",
                                json_integer(app->readinessHttpStatus));
            json_object_set_new(entry,
                                "reason",
                                json_string(app->readinessReason));
            json_object_set_new(entry,
                                "requestId",
                                app->readinessRequestId[0] ?
                                json_string(app->readinessRequestId) :
                                json_null());
            json_object_set_new(entry,
                                "since",
                                json_integer(app->readinessSince));
            json_object_set_new(entry,
                                "checkedAt",
                                json_integer(app->readinessCheckedAt));
            json_array_append_new(apps, entry);
            app = app->next;
        }
        space = space->next;
    }

    json_object_set_new(root, "apps", apps);
    pthread_mutex_unlock(&monitor->mutex);

    return root;
}

json_t *readiness_connectivity_json(ReadinessMonitor *monitor) {

    json_t *root = NULL;

    root = json_object();
    if (!root) {
        return NULL;
    }

    if (!monitor) {
        json_object_set_new(root, "known", json_false());
        json_object_set_new(root, "connected", json_false());
        json_object_set_new(root,
                            "reason",
                            json_string("readiness monitor unavailable"));
        return root;
    }

    pthread_mutex_lock(&monitor->mutex);
    json_object_set_new(root,
                        "known",
                        json_boolean(monitor->meshKnown));
    json_object_set_new(root,
                        "connected",
                        json_boolean(monitor->meshConnected));
    json_object_set_new(root,
                        "reason",
                        json_string(monitor->meshReason));
    json_object_set_new(root,
                        "checkedAt",
                        json_integer(monitor->meshCheckedAt));
    pthread_mutex_unlock(&monitor->mutex);

    return root;
}
