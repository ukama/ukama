/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "update_lab.h"
#include "log.h"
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
                  FILE *output, ulab_error_t *err) {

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
        if (output && dup2(fileno(output), STDOUT_FILENO) < 0) {
            _exit(127);
        }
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

/* Read each node/app once, before a phase can change or disconnect it. */
static int read_version(const runtime_t *rt, node_t *node, const char *app,
                        ulab_error_t *err) {

    const char *args[] = {UPDATE_SCRIPT, "--version", node->id,
                          node->bff_id, rt->run_dir, app, NULL};
    char value[ULAB_MAX_REF + 1] = {0};
    FILE *output = NULL;
    size_t len = 0;
    int rc = ULAB_ERR;

    if (world_app_version(node, app)) {
        return ULAB_OK;
    }
    if (node->physical || runtime_is_hardware(rt)) {
        return error(err, "Live app version detection requires a lab node");
    }
    output = tmpfile();
    if (!output) {
        return error(err, "Cannot open app version output");
    }
    rc = invoke(rt->script_dir, args, output, err);
    if (rc == ULAB_OK && !fseek(output, 0, SEEK_SET)) {
        len = fread(value, 1, sizeof(value), output);
        if (ferror(output)) {
            len = 0;
        }
    }
    fclose(output);
    if (len < 2 || len == sizeof(value) || value[len - 1] != '\n' ||
        strcspn(value, "\r\n") != len - 1) {
        snprintf(err->msg, sizeof(err->msg),
                 "Cannot detect current version: node=%.256s app=%.128s",
                 node->ref, app);
        return ULAB_ERR;
    }
    value[len - 1] = '\0';
    if (!node->app_versions) {
        node->app_versions = json_object();
    }
    if (!node->app_versions ||
        json_object_set_new(node->app_versions, app, json_string(value))) {
        return error(err, "Cannot save current app version");
    }
    ulab_status("SOFTWARE", "node=%s app=%s current=%s",
                node->ref, app, value);
    return ULAB_OK;
}

static int check_version(const runtime_t *rt, world_t *world,
                         check_spec_t *check, const selector_t *page,
                         ulab_error_t *err) {

    selector_result_t nodes = {0};
    const selector_t *selector = &check->nodes;
    node_t *node = NULL;
    size_t i = 0;
    int rc = ULAB_OK;

    if (!ulab_streq(check->expected, ULAB_CURRENT_VERSION) &&
        !ulab_streq(check->current_version, ULAB_CURRENT_VERSION)) {
        return ULAB_OK;
    }
    if (!check->app[0] || ulab_streq(check->app, "all")) {
        return error(err, "Current version requires a named application");
    }
    if (check->type == CHECK_WEB_FIELD_EQUALS) {
        if (!page || page->kind != SEL_REF) {
            return error(err, "Current version requires a node detail page");
        }
        selector = page;
    }
    if (selector_resolve_nodes(world, selector, &nodes, err)) {
        selector_result_free(&nodes);
        return ULAB_ERR;
    }
    if (!nodes.count) {
        rc = error(err, "No nodes selected for app version detection");
    }
    for (i = 0; i < nodes.count; i++) {
        node = &world->nodes[nodes.idx[i]];
        rc = read_version(rt, node, check->app, err);
        if (rc != ULAB_OK) {
            break;
        }
        if (check->type == CHECK_WEB_FIELD_EQUALS) {
            rc = ulab_copy(check->expected, sizeof(check->expected),
                           world_app_version(node, check->app));
        }
    }
    selector_result_free(&nodes);
    return rc;
}

int update_versions(scenario_t *scenario, world_t *world,
                    const runtime_t *rt, ulab_error_t *err) {

    const selector_t *page = NULL;
    const event_spec_t *event = NULL;
    phase_spec_t *phase = NULL;
    size_t i = 0;
    size_t j = 0;

    for (i = 0; i < scenario->phase_count; i++) {
        phase = &scenario->phases[i];
        for (j = 0; j < phase->event_count; j++) {
            event = &phase->events[j];
            if (event->type == EVT_WEB_OPEN ||
                (event->type == EVT_WEB_ACTION &&
                 event->nodes.kind == SEL_REF)) {
                page = &event->nodes;
            }
        }
        for (j = 0; j < phase->check_count; j++) {
            if (check_version(rt, world, &phase->checks[j], page, err)) {
                return ULAB_ERR;
            }
        }
    }
    for (i = 0; i < scenario->final_check_count; i++) {
        if (check_version(rt, world, &scenario->final_checks[i], page, err)) {
            return ULAB_ERR;
        }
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
    return invoke(scripts, args, NULL, err);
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
                if (invoke(scripts, args, NULL, err)) {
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
    if (invoke(rt->script_dir, args, NULL, err)) {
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
    return invoke(rt->script_dir, args, NULL, err);
}
