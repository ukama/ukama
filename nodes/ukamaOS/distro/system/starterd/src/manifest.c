/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <jansson.h>

#include "manifest.h"
#include "space.h"
#include "app.h"

#include "usys_log.h"
#include "usys_services.h"
#include "usys_api.h"
#include "usys_file.h"

/* forward decleration */
static void m_free_app(App *a);

static bool m_is_valid_name(const char *s) {

    const char *p = NULL;

    if (!s || !*s) {
        return false;
    }

    p = s;
    while (*p) {
        if ((*p >= 'a' && *p <= 'z') ||
            (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') ||
            (*p == '-') || (*p == '_') || (*p == '.')) {
            p++;
            continue;
        }
        return false;
    }

    return true;
}

static char** m_parse_str_array(json_t *arr, int *countOut) {

    size_t i = 0;
    size_t n = 0;
    char **out = NULL;
    json_t *v = NULL;

    if (countOut) {
        *countOut = 0;
    }
    if (!arr || !json_is_array(arr)) {
        return NULL;
    }

    n = json_array_size(arr);
    if (n == 0) {
        return NULL;
    }

    out = calloc(n + 1, sizeof(char*));
    if (!out) {
        return NULL;
    }

    for (i = 0; i < n; i++) {
        v = json_array_get(arr, i);
        if (!json_is_string(v)) {
            continue;
        }
        out[i] = strdup(json_string_value(v));
    }

    out[n] = NULL;
    if (countOut) {
        *countOut = (int)n;
    }
    return out;
}

static char** m_parse_env_object(json_t *obj, int *countOut) {

    const char *key = NULL;
    json_t *val = NULL;
    size_t n = 0;
    size_t i = 0;
    char **out = NULL;
    char *kv = NULL;
    const char *vs = NULL;
    char tmp[64] = {0};

    if (countOut) {
        *countOut = 0;
    }
    if (!obj || !json_is_object(obj)) {
        return NULL;
    }

    n = json_object_size(obj);
    if (n == 0) {
        return NULL;
    }

    out = calloc(n + 1, sizeof(char*));
    if (!out) {
        return NULL;
    }

    i = 0;
    json_object_foreach(obj, key, val) {
        if (!key) {
            continue;
        }
        if (json_is_string(val)) {
            vs = json_string_value(val);
        } else if (json_is_integer(val)) {
            snprintf(tmp, sizeof(tmp), "%lld",
                     (long long)json_integer_value(val));
            vs = tmp;
        } else if (json_is_boolean(val)) {
            vs = json_is_true(val) ? "true" : "false";
        } else {
            continue;
        }

        kv = NULL;
        if (asprintf(&kv, "%s=%s", key, vs) < 0) {
            kv = NULL;
        }
        out[i++] = kv;
        if (i >= n) {
            break;
        }
    }

    out[i] = NULL;
    if (countOut) {
        *countOut = (int)i;
    }
    return out;
}

static void m_free_argv(char **argv) {

    int i = 0;

    if (!argv) {
        return;
    }
    for (i = 0; argv[i]; i++) {
        free(argv[i]);
    }
    free(argv);
}

static void m_free_envp(char **envp) {

    int i = 0;

    if (!envp) {
        return;
    }
    for (i = 0; envp[i]; i++) {
        free(envp[i]);
    }
    free(envp);
}

/* A legacy readiness setting alone never authorizes partition B. */
static bool m_health(App *app, json_t *object) {

    json_t *enabled = NULL;
    json_t *mode = NULL;
    const char *value = NULL;

    app->healthEnabled = app->readinessRequired;
    if (!object) {
        return true;
    }
    if (!json_is_object(object)) {
        return false;
    }

    enabled = json_object_get(object, "enabled");
    mode = json_object_get(object, "recoveryMode");
    if (enabled && !json_is_boolean(enabled)) {
        return false;
    }
    app->healthEnabled = !enabled || json_is_true(enabled);
    if (!mode) {
        return true;
    }

    value = json_string_value(mode);
    if (!value || strlen(value) != json_string_length(mode)) {
        return false;
    }

    if (!strcmp(value, "always")) {
        app->recoverOnFailure = app->healthEnabled;
        return true;
    }
    if (!strcmp(value, "afterUpdate")) {
        app->afterUpdate = app->healthEnabled;
        return true;
    }
    return !strcmp(value, "never");
}

static App* m_parse_app(const char *spaceName, json_t *j) {

    App *a = NULL;
    json_t *v = NULL;
    const char *name = NULL;
    const char *service = NULL;
    const char *tag = NULL;
    const char *cmd = NULL;
    const char *workdir = NULL;
    const char *guard = NULL;
    int svcPort = 0;

    if (!json_is_object(j)) {
        return NULL;
    }

    v = json_object_get(j, "name");
    name = json_is_string(v) ? json_string_value(v) : NULL;

    v = json_object_get(j, "service");
    if (v && !json_is_string(v)) {
        usys_log_error("manifest: service must be a string");
        return NULL;
    }
    service = v ? json_string_value(v) : name;

    v = json_object_get(j, "tag");
    tag = json_is_string(v) ? json_string_value(v) : NULL;

    v = json_object_get(j, "cmd");
    cmd = json_is_string(v) ? json_string_value(v) : NULL;

    v = json_object_get(j, "workdir");
    workdir = json_is_string(v) ? json_string_value(v) : NULL;

    v = json_object_get(j, "lifecycleGuard");
    guard = v ? json_string_value(v) : NULL;

    if (v && (!guard || strncmp(guard, "http://", 7) || strlen(guard) > 255)) {
        usys_log_error("manifest: lifecycleGuard must be an HTTP URL");

        return NULL;
    }

    if (!m_is_valid_name(name) ||
        !m_is_valid_name(service) ||
        !m_is_valid_name(spaceName)) {
        usys_log_error("manifest: invalid app/service/space name");
        return NULL;
    }

    if (!tag || !*tag) {
        tag = "latest";
    }
    if (!cmd || !*cmd) {
        usys_log_error("manifest: missing cmd for %s/%s", spaceName, name);
        return NULL;
    }

    a = calloc(1, sizeof(*a));
    if (!a) {
        return NULL;
    }

    a->space   = strdup(spaceName);
    a->name    = strdup(name);
    a->service = strdup(service);
    a->tag     = strdup(tag);
    a->cmd     = strdup(cmd);
    a->workdir = workdir ? strdup(workdir) : NULL;

    a->lifecycleGuard = guard ? strdup(guard) : NULL;
    a->guardActive    = guard != NULL;

    if (!a->space || !a->name || !a->service || !a->tag || !a->cmd ||
        (workdir && !a->workdir) || (guard && !a->lifecycleGuard)) {
        m_free_app(a);
        return NULL;
    }

    v = json_object_get(j, "argv");
    a->argv = m_parse_str_array(v, &a->argc);
    if (!a->argv) {
        a->argv = calloc(2, sizeof(char *));
        if (a->argv) {
            a->argv[0] = strdup(cmd);
            a->argv[1] = NULL;
            a->argc = 1;
        }
    }

    if (!a->argv) {
        m_free_app(a);
        return NULL;
    }

    v = json_object_get(j, "env");
    a->envp = m_parse_env_object(v, &a->envc);

    svcPort = usys_find_service_port(a->service);
    if (svcPort > 0) {
        a->port = svcPort;
    } else {
        v = json_object_get(j, "port");
        a->port = json_is_integer(v) ? (int)json_integer_value(v) : 0;
        if (a->port <= 0) {
            usys_log_warn("manifest: app %s service %s has no port",
                          a->name,
                          a->service);
        }
    }

    a->state        = APP_STATE_STOPPED;
    a->reason       = APP_REASON_NONE;
    a->installState = INSTALL_STATE_NONE;
    a->pid          = 0;
    a->pgid         = 0;
    a->lastPid      = 0;
    a->lastPgid     = 0;
    a->lastGoodTag  = strdup(tag);

    v = json_object_get(j, "readiness");
    a->readinessRequired =
        (json_is_string(v) &&
         strcasecmp(json_string_value(v), "yes") == 0);
    a->readinessState = a->readinessRequired ?
                        APP_READINESS_PENDING :
                        APP_READINESS_IGNORED;
    if (a->readinessRequired) {
        snprintf(a->readinessReason,
                 sizeof(a->readinessReason),
                 "waiting for startup");
    }

    if (!m_health(a, json_object_get(j, "health"))) {
        usys_log_error("manifest: invalid health policy for %s/%s",
                       spaceName, name);
        m_free_app(a);
        return NULL;
    }

    if (!a->lastGoodTag) {
        m_free_app(a);
        return NULL;
    }

    return a;
}

static void m_free_app(App *a) {

    if (!a) {
        return;
    }

    free(a->space);
    free(a->name);
    free(a->service);
    free(a->tag);
    free(a->cmd);
    m_free_argv(a->argv);
    m_free_envp(a->envp);
    free(a->workdir);
    free(a->lifecycleGuard);
    free(a->lastGoodTag);
    free(a);
}

static void m_free_space(Space *s) {

    App *a = NULL;
    App *n = NULL;

    if (!s) {
        return;
    }

    a = s->appList;
    while (a) {
        n = a->next;
        m_free_app(a);
        a = n;
    }

    free(s->name);
    free(s);
}

bool manifest_load(Config *config, Space **spaceListOut) {

    json_error_t err = {0};
    json_t *root = NULL;
    json_t *spaces = NULL;
    size_t i = 0;
    size_t n = 0;
    json_t *js = NULL;
    json_t *apps = NULL;
    json_t *capps = NULL;
    json_t *arr = NULL;
    const char *spaceName = NULL;
    Space *head = NULL;
    Space *tail = NULL;
    Space *s = NULL;
    App *a = NULL;
    App *alast = NULL;
    json_t *readyTimeout = NULL;
    size_t j = 0;

    if (!config || !spaceListOut) {
        return false;
    }

    *spaceListOut = NULL;

    root = json_load_file(config->manifestPath, JSON_REJECT_DUPLICATES, &err);
    if (!root) {
        usys_log_error("manifest: load failed %s:%d %s",
                       err.source, err.line, err.text);
        return false;
    }

    readyTimeout = json_object_get(root, "ready_timeout_sec");
    if (json_is_integer(readyTimeout) &&
        json_integer_value(readyTimeout) > 0) {
        config->readyTimeoutSec =
            (int)json_integer_value(readyTimeout);
    }

    spaces = json_object_get(root, "spaces");
    if (!json_is_array(spaces)) {
        usys_log_error("manifest: missing spaces array");
        json_decref(root);
        return false;
    }

    head = NULL;
    tail = NULL;

    n = json_array_size(spaces);
    for (i = 0; i < n; i++) {

        js = json_array_get(spaces, i);
        if (!json_is_object(js)) {
            continue;
        }

        spaceName = NULL;
        if (json_is_string(json_object_get(js, "name"))) {
            spaceName = json_string_value(json_object_get(js, "name"));
        }

        if (!m_is_valid_name(spaceName)) {
            usys_log_error("manifest: invalid space name");
            continue;
        }

        s = calloc(1, sizeof(*s));
        if (!s) {
            continue;
        }

        s->name = strdup(spaceName);
        s->appList = NULL;
        s->next = NULL;

        apps = json_object_get(js, "apps");
        capps = json_object_get(js, "capps");
        arr = json_is_array(apps) ? apps : capps;
        if (!json_is_array(arr)) {
            usys_log_error("manifest: space %s missing apps/capps array",
                           spaceName);
            m_free_space(s);
            continue;
        }

        alast = NULL;
        for (j = 0; j < json_array_size(arr); j++) {
            a = m_parse_app(spaceName, json_array_get(arr, j));
            if (!a) {
                m_free_space(s);
                manifest_free(head);
                json_decref(root);
                return false;
            }

            if (!s->appList) {
                s->appList = a;
            }
            if (alast) {
                alast->next = a;
            }
            alast = a;
        }

        if (!s->appList) {
            usys_log_error("manifest: space %s has no valid apps", spaceName);
            m_free_space(s);
            continue;
        }

        if (!head) {
            head = s;
        }
        if (tail) {
            tail->next = s;
        }
        tail = s;
    }

    json_decref(root);

    if (!head) {
        usys_log_error("manifest: no valid spaces");
        return false;
    }

    *spaceListOut = head;
    return true;
}

void manifest_free(Space *spaceList) {

    Space *s = NULL;
    Space *n = NULL;

    s = spaceList;
    while (s) {
        n = s->next;
        m_free_space(s);
        s = n;
    }
}
