/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "update_lab.h"
#include "runtime_hardware.h"
#include "util.h"

#define BOARD_SCRIPT "check-board-recovery.sh"
#define UPDATE_SCRIPT "verify-update.sh"

static int error(ulab_error_t *err, const char *message) {

    snprintf(err->msg, sizeof(err->msg), "%s", message);
    return ULAB_ERR;
}

/* Keep scenario arguments out of the shell. The helpers save their own
 * evidence in the run directory and undo any temporary faults on exit. */
static int invoke(const char *scripts, const char *const args[],
                  ulab_error_t *err) {

    char path[ULAB_MAX_PATH] = {0};
    pid_t child = 0;
    pid_t done = 0;
    int status = 0;
    int n = 0;

    n = snprintf(path, sizeof(path), "%s/%s", scripts, args[0]);
    if (n < 0 || (size_t)n >= sizeof(path) || access(path, X_OK)) {
        return error(err, "Missing executable lab recovery helper");
    }
    child = fork();
    if (child < 0) {
        return error(err, "Cannot start lab recovery helper");
    }
    if (!child) {
        execv(path, (char *const *)args);
        _exit(127);
    }
    do {
        done = waitpid(child, &status, 0);
    } while (done < 0 && errno == EINTR);
    if (done != child || !WIFEXITED(status) || WEXITSTATUS(status)) {
        snprintf(err->msg, sizeof(err->msg), "%s %s failed", args[0], args[1]);
        return ULAB_ERR;
    }
    return ULAB_OK;
}

static const node_t *board_node(const event_spec_t *event,
                                const world_t *world, ulab_error_t *err) {

    selector_result_t selected = {0};
    const node_t *node = NULL;
    const char *armed = getenv("ULAB_RECOVERY_ARM");

    if (selector_resolve_nodes(world, &event->nodes, &selected, err)) {
        return NULL;
    }
    if (selected.count == 1) {
        node = &world->nodes[selected.idx[0]];
    }
    selector_result_free(&selected);
    if (!node || !node->physical || !armed || strcmp(armed, node->id)) {
        error(err, "Set ULAB_RECOVERY_ARM to the one selected hardware ID");
        return NULL;
    }
    return node;
}

static int board_preflight(const event_spec_t *event, const world_t *world,
                           const char *scripts, int live, ulab_error_t *err) {

    const char *adapter = getenv("ULAB_RECOVERY_ADAPTER");
    const node_t *node = board_node(event, world, err);
    const char *args[] = {BOARD_SCRIPT, "--preflight", NULL, event->target,
                          NULL};
    struct stat st = {0};

    if (!node) {
        return ULAB_ERR;
    }
    if (!adapter || *adapter != '/' || stat(adapter, &st) ||
        !S_ISREG(st.st_mode) || access(adapter, X_OK)) {
        return error(err, "Set ULAB_RECOVERY_ADAPTER to an absolute "
                     "executable bench adapter path");
    }
    if (!live) {
        return ULAB_OK;
    }
    args[2] = node->id;
    return invoke(scripts, args, err);
}

int update_preflight(const scenario_t *scenario, const world_t *world,
                     const char *scripts, int live, ulab_error_t *err) {

    const event_spec_t *event = NULL;
    const phase_spec_t *phase = NULL;
    const char *args[] = {UPDATE_SCRIPT, "--preflight", NULL};
    int checked = 0;
    size_t i = 0;
    size_t j = 0;

    for (i = 0; i < scenario->phase_count; i++) {
        phase = &scenario->phases[i];
        for (j = 0; j < phase->event_count; j++) {
            event = &phase->events[j];
            if (event->type == EVT_BOARD_RECOVERY &&
                board_preflight(event, world, scripts, live, err)) {
                return ULAB_ERR;
            }
            if (event->type == EVT_SOFTWARE_UPDATE &&
                event->verify_update[0] && live && !checked) {
                if (invoke(scripts, args, err)) {
                    return ULAB_ERR;
                }
                checked = 1;
            }
        }
    }
    return ULAB_OK;
}

int board_recovery(event_ctx_t *ctx, const event_spec_t *event,
                   ulab_error_t *err) {

    runtime_t *rt = ctx->runtime;
    const node_t *node = board_node(event, ctx->world, err);
    char seconds[24] = {0};
    const char *args[] = {BOARD_SCRIPT, NULL, event->target, rt->run_dir,
                          seconds, NULL};

    if (!node || !runtime_is_hardware(rt) ||
        hardware_runtime_healthy(rt, err)) {
        return ULAB_ERR;
    }
    args[1] = node->id;
    snprintf(seconds, sizeof(seconds), "%llu",
             (unsigned long long)event->amount_mb);
    if (invoke(rt->script_dir, args, err)) {
        return ULAB_ERR;
    }
    return hardware_runtime_healthy(rt, err);
}

int update_observe(runtime_t *rt, const node_t *node,
                   const event_spec_t *event, const char *step,
                   ulab_error_t *err) {

    char seconds[24] = {0};
    const char *args[] = {UPDATE_SCRIPT, step, node->id, node->bff_id,
                          rt->run_dir, event->app, event->tag,
                          event->verify_update, event->fault, seconds, NULL};

    if (!event->verify_update[0]) {
        return ULAB_OK;
    }
    if (node->physical || runtime_is_hardware(rt)) {
        return error(err, "Virtual update observation requires a lab node");
    }
    snprintf(seconds, sizeof(seconds), "%llu",
             (unsigned long long)event->amount_mb);
    return invoke(rt->script_dir, args, err);
}
