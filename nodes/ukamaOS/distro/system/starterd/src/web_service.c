/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ulfius.h>
#include <jansson.h>

#include "usys_log.h"
#include "starterd.h"
#include "version.h"
#include "web_service.h"
#include "web_client.h"
#include "network.h"
#include "supervisor.h"
#include "http_status.h"
#include "app.h"
#include "readiness.h"
#include "installer.h"
#include "state_store.h"
#include "sync.h"

static int ws_reply_text(struct _u_response *resp,
                         int status,
                         const char *text) {

    ulfius_set_string_body_response(resp, status, text ? text : "");
    return U_CALLBACK_CONTINUE;
}

static json_t *ws_load_json_body(const struct _u_request *req) {

    json_error_t err = {0};

    if (!req || !req->binary_body || req->binary_body_length <= 0) {
        usys_log_error("web: empty json body");
        return NULL;
    }

    return json_loadb((const char *)req->binary_body,
                      req->binary_body_length,
                      JSON_REJECT_DUPLICATES,
                      &err);
}

static bool ws_app_exists(StarterContext *ctx,
                          const char *space,
                          const char *name) {

    if (!ctx || !ctx->spaceList || !space || !name) {
        return false;
    }

    if (!app_find(ctx->spaceList, space, name)) {
        usys_log_error("web: app not found: space=%s name=%s", space, name);
        return false;
    }

    return true;
}

/* The backend can omit the space only when the app name is unique. */
static int ws_update_space(StarterContext *ctx,
                           const char *name,
                           const char **space) {

    Space *sp = NULL;
    App *app = NULL;
    const char *found = NULL;

    for (sp = ctx->spaceList; sp; sp = sp->next) {
        if (*space && strcmp(*space, sp->name)) {
            continue;
        }
        for (app = sp->appList; app; app = app->next) {
            if (strcmp(name, app->name)) {
                continue;
            }
            if (found) {
                return HttpStatus_Conflict;
            }
            found = sp->name;
        }
    }

    if (!found) {
        return HttpStatus_NotFound;
    }
    *space = found;
    return HttpStatus_OK;
}

static int ws_ping_cb(const struct _u_request *req,
                      struct _u_response *resp,
                      void *userData) {

    (void)req;
    (void)userData;

    return ws_reply_text(resp,
                         HttpStatus_OK,
                         HttpStatusStr(HttpStatus_OK));
}

static int ws_version_cb(const struct _u_request *req,
                         struct _u_response *resp,
                         void *userData) {

    (void)req;
    (void)userData;

    return ws_reply_text(resp,
                         HttpStatus_OK,
                         VERSION);
}

static int ws_ready_cb(const struct _u_request *req,
                       struct _u_response *resp,
                       void *userData) {

    StarterContext *ctx = NULL;
    NodeReadinessState state = NODE_READINESS_PENDING;
    json_t *json = NULL;
    char reason[STARTERD_READY_REASON_LEN] = {0};
    int status = 0;

    (void)req;

    ctx = (StarterContext *)userData;
    state = readiness_get(ctx ? ctx->readiness : NULL,
                          reason,
                          sizeof(reason));

    status = HttpStatus_Accepted;
    if (state == NODE_READINESS_READY) {
        status = HttpStatus_OK;
    } else if (state == NODE_READINESS_FAULTY) {
        status = HttpStatus_ServiceUnavailable;
    }

    json = json_object();
    if (!json) {
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    json_object_set_new(json,
                        "ready",
                        json_boolean(state == NODE_READINESS_READY));
    if (state != NODE_READINESS_READY) {
        json_object_set_new(json, "reason", json_string(reason));
    }

    ulfius_set_json_body_response(resp, status, json);
    json_decref(json);
    return U_CALLBACK_CONTINUE;
}

static int ws_status_cb(const struct _u_request *req,
                        struct _u_response *resp,
                        void *userData) {

    StarterContext *ctx = NULL;
    json_t *j = NULL;
    json_t *meta = NULL;
    json_t *readiness = NULL;
    json_t *connectivity = NULL;
    char *body = NULL;

    (void)req;

    ctx = (StarterContext *)userData;
    if (!ctx || !ctx->spaceList) {
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    meta = json_object();
    j = meta ? health_status(&ctx->health, meta) : NULL;
    if (!j) {
        json_decref(meta);
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    json_object_set_new(meta, "updateInProgress",
                        json_boolean(ctx->updateInProgress));
    json_object_set_new(meta, "terminateRequested",
                        json_boolean(ctx->terminateRequested));
    json_object_set_new(meta, "restartRequested",
                        json_boolean(ctx->restartRequested));
    json_object_set_new(meta, "switchRequested",
                        json_boolean(ctx->switchRequested));
    json_object_set_new(meta, "exitCode", json_integer(ctx->exitCode));

    readiness = readiness_status_json(ctx->readiness);
    connectivity = readiness_connectivity_json(ctx->readiness);
    if (readiness) {
        json_object_set_new(meta, "readiness", readiness);
    }
    if (connectivity) {
        json_object_set_new(meta, "connectivity", connectivity);
    }
    sync_status(meta);
    json_object_set_new(j, "starterd", meta);

    body = json_dumps(j, JSON_INDENT(2));
    json_decref(j);

    ulfius_add_header_to_response(resp, "Content-Type", "application/json");
    ulfius_set_string_body_response(resp,
                                    HttpStatus_OK,
                                    body ? body : "{}");
    free(body);

    return U_CALLBACK_CONTINUE;
}

static bool ws_valid_hub(const char *hub) {

    return hub && *hub && *hub != '[' && !strpbrk(hub, "\r\n\t ");
}

static int ws_update_hub(json_t *value, Action *action) {

    json_t *item = NULL;
    const char *hub = NULL;
    size_t i = 0;

    if (!value) {
        return HttpStatus_OK;
    }

    if (json_is_string(value)) {
        hub = json_string_value(value);
        if (!ws_valid_hub(hub)) {
            return HttpStatus_BadRequest;
        }
        action->hub = strdup(hub);
    } else if (json_is_array(value)) {
        if (!json_array_size(value) || json_array_size(value) > 8) {
            return HttpStatus_BadRequest;
        }
        json_array_foreach(value, i, item) {
            if (!ws_valid_hub(json_string_value(item))) {
                return HttpStatus_BadRequest;
            }
        }
        action->hub = json_dumps(value, JSON_COMPACT);
    } else {
        return HttpStatus_BadRequest;
    }

    return action->hub ? HttpStatus_OK : HttpStatus_InternalServerError;
}

static int ws_parse_update(StarterContext *ctx, json_t *body, Action **out) {

    const char *space = NULL;
    const char *name = NULL;
    const char *tag = NULL;
    const char *id = NULL;
    const char *digest = NULL;
    json_t *hub = NULL;
    Action *action = NULL;
    int status = 0;
    size_t i = 0;

    if (!body || json_unpack(body, "{s:s,s:s,s?:s,s?:o,s?:s,s?:s!}",
                             "name", &name, "tag", &tag,
                             "space", &space, "hub", &hub,
                             "operationId", &id, "sha256", &digest)) {
        return HttpStatus_BadRequest;
    }

    if (!*name || (space && !*space) || !installer_valid_tag(tag) ||
        strlen(tag) >= UPDATE_TAG_SIZE || (id && !update_id_valid(id)) ||
        (digest && !update_digest_valid(digest))) {
        return HttpStatus_BadRequest;
    }

    status = ws_update_space(ctx, name, &space);
    if (status != HttpStatus_OK) {
        return status;
    }

    action = action_new(ACTION_UPDATE_APP, space, name, tag, NULL);
    if (!action) {
        return HttpStatus_InternalServerError;
    }

    status = ws_update_hub(hub, action);
    if (status != HttpStatus_OK) {
        action_free(action);
        return status;
    }
    if (id) {
        strcpy(action->operationId, id);
    } else if (!update_new_id(action->operationId)) {
        action_free(action);
        return HttpStatus_InternalServerError;
    }
    if (digest) {
        for (i = 0; digest[i]; i++) {
            action->digest[i] = tolower((unsigned char)digest[i]);
        }
        action->digest[i] = '\0';
    }

    *out = action;
    return HttpStatus_OK;
}

static int ws_results_cb(const struct _u_request *req,
                         struct _u_response *resp,
                         void *userData) {

    json_t *body = ws_load_json_body(req);
    int status = HttpStatus_BadRequest;

    (void)userData;
    if (sync_ack(body)) {
        status = HttpStatus_OK;
    }
    json_decref(body);
    return ws_reply_text(resp, status, HttpStatusStr(status));
}

static int ws_update_cb(const struct _u_request *req,
                        struct _u_response *resp,
                        void *userData) {

    StarterContext *ctx = userData;
    json_t *body = NULL;
    json_t *receipt = NULL;
    Action *action = NULL;
    int status = 0;

    if (!ctx || !ctx->supervisor || !ctx->spaceList) {
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    body = ws_load_json_body(req);
    if (json_object_get(body, "challenge")) {
        status = sync_challenge(body) ? HttpStatus_OK : 403;
        json_decref(body);
        return ws_reply_text(resp, status, HttpStatusStr(status));
    }

    /* A replay returns the original receipt, even while Starter is busy. */
    status = ws_parse_update(ctx, body, &action);
    if (status == HttpStatus_OK) {
        status = supervisor_update(ctx->supervisor, action, &receipt);
        if (status != HttpStatus_Accepted) {
            action_free(action);
        }
    }
    if (status == 400 || status == 403 || status == 404 || status == 409) {
        state_store_reject(body, status);
    }
    json_decref(body);
    if (status == HttpStatus_OK || status == HttpStatus_Accepted) {
        ulfius_set_json_body_response(resp, status, receipt);
    } else {
        ws_reply_text(resp, status, HttpStatusStr(status));
    }
    json_decref(receipt);
    return U_CALLBACK_CONTINUE;
}

static int ws_update_status_cb(const struct _u_request *req,
                               struct _u_response *resp,
                               void *userData) {

    const char *id = u_map_get(req->map_url, "operationId");
    json_t *record = NULL;

    (void)userData;

    if (!update_id_valid(id)) {
        return ws_reply_text(resp,
                             HttpStatus_BadRequest,
                             HttpStatusStr(HttpStatus_BadRequest));
    }

    record = state_store_get(id);
    if (!record) {
        return ws_reply_text(resp,
                             HttpStatus_NotFound,
                             HttpStatusStr(HttpStatus_NotFound));
    }

    ulfius_set_json_body_response(resp, HttpStatus_OK, record);
    json_decref(record);
    return U_CALLBACK_CONTINUE;
}

static int ws_terminate_cb(const struct _u_request *req,
                           struct _u_response *resp,
                           void *userData) {

    StarterContext *ctx = NULL;
    json_t *j = NULL;
    json_t *v = NULL;
    const char *space = NULL;
    const char *name = NULL;
    Action *a = NULL;

    ctx = (StarterContext *)userData;
    if (!ctx || !ctx->queue || !ctx->supervisor || !ctx->spaceList) {
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    if (ctx->switchRequested ||
        ctx->updateInProgress ||
        ctx->terminateRequested ||
        ctx->restartRequested) {
        return ws_reply_text(resp,
                             HttpStatus_Conflict,
                             HttpStatusStr(HttpStatus_Conflict));
    }

    j = ws_load_json_body(req);
    if (!j) {
        return ws_reply_text(resp,
                             HttpStatus_BadRequest,
                             HttpStatusStr(HttpStatus_BadRequest));
    }

    v = json_object_get(j, "space");
    space = json_is_string(v) ? json_string_value(v) : NULL;

    v = json_object_get(j, "name");
    name = json_is_string(v) ? json_string_value(v) : NULL;

    if (!space || !name) {
        json_decref(j);
        return ws_reply_text(resp,
                             HttpStatus_BadRequest,
                             HttpStatusStr(HttpStatus_BadRequest));
    }

    if (!ws_app_exists(ctx, space, name)) {
        json_decref(j);
        return ws_reply_text(resp,
                             HttpStatus_NotFound,
                             HttpStatusStr(HttpStatus_NotFound));
    }


    a = action_new(ACTION_TERMINATE_APP, space, name, NULL, NULL);
    json_decref(j);

    if (!a || !supervisor_submit(ctx->supervisor, a)) {
        action_free(a);
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    return ws_reply_text(resp,
                         HttpStatus_Accepted,
                         HttpStatusStr(HttpStatus_Accepted));
}

static int ws_restart_cb(const struct _u_request *req,
                         struct _u_response *resp,
                         void *userData) {

    StarterContext *ctx = NULL;
    json_t *json = NULL;
    json_t *value = NULL;
    const char *space = NULL;
    const char *name = NULL;
    Action *action = NULL;

    ctx = (StarterContext *)userData;
    if (!ctx || !ctx->queue || !ctx->supervisor || !ctx->spaceList) {
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    if (ctx->switchRequested ||
        ctx->updateInProgress ||
        ctx->terminateRequested ||
        ctx->restartRequested) {
        return ws_reply_text(resp,
                             HttpStatus_Conflict,
                             HttpStatusStr(HttpStatus_Conflict));
    }

    json = ws_load_json_body(req);
    if (!json) {
        return ws_reply_text(resp,
                             HttpStatus_BadRequest,
                             HttpStatusStr(HttpStatus_BadRequest));
    }

    value = json_object_get(json, "space");
    space = json_is_string(value) ? json_string_value(value) : NULL;
    value = json_object_get(json, "name");
    name = json_is_string(value) ? json_string_value(value) : NULL;

    if (!space || !name) {
        json_decref(json);
        return ws_reply_text(resp,
                             HttpStatus_BadRequest,
                             HttpStatusStr(HttpStatus_BadRequest));
    }

    if (!ws_app_exists(ctx, space, name)) {
        json_decref(json);
        return ws_reply_text(resp,
                             HttpStatus_NotFound,
                             HttpStatusStr(HttpStatus_NotFound));
    }

    action = action_new(ACTION_RESTART_APP, space, name, NULL, NULL);
    json_decref(json);

    if (!action || !supervisor_submit(ctx->supervisor, action)) {
        action_free(action);
        return ws_reply_text(resp,
                             HttpStatus_InternalServerError,
                             HttpStatusStr(HttpStatus_InternalServerError));
    }

    return ws_reply_text(resp,
                         HttpStatus_Accepted,
                         HttpStatusStr(HttpStatus_Accepted));
}

static int ws_cb_not_allowed(const struct _u_request *request,
                             struct _u_response *response,
                             void *user_data) {

    const char *allowedMethod = (const char *)user_data;

    (void)request;

    u_map_put(response->map_header, "Allow", allowedMethod);
    ulfius_set_string_body_response(response,
                                    HttpStatus_MethodNotAllowed,
                                    HttpStatusStr(HttpStatus_MethodNotAllowed));
    return U_CALLBACK_CONTINUE;
}

static void setup_unsupported_methods(UInst *instance,
                                      const char *allowedMethod,
                                      const char *prefix,
                                      const char *resource) {

    if (strcmp(allowedMethod, "GET") != 0) {
        ulfius_add_endpoint_by_val(instance, "GET",
                                   prefix, resource, 0,
                                   &ws_cb_not_allowed,
                                   (void *)allowedMethod);
    }

    if (strcmp(allowedMethod, "POST") != 0) {
        ulfius_add_endpoint_by_val(instance, "POST",
                                   prefix, resource, 0,
                                   &ws_cb_not_allowed,
                                   (void *)allowedMethod);
    }

    if (strcmp(allowedMethod, "PUT") != 0) {
        ulfius_add_endpoint_by_val(instance, "PUT",
                                   prefix, resource, 0,
                                   &ws_cb_not_allowed,
                                   (void *)allowedMethod);
    }

    if (strcmp(allowedMethod, "DELETE") != 0) {
        ulfius_add_endpoint_by_val(instance, "DELETE",
                                   prefix, resource, 0,
                                   &ws_cb_not_allowed,
                                   (void *)allowedMethod);
    }
}

bool web_service_start(StarterContext *ctx) {

    if (!ctx || !ctx->uInstance) {
        return false;
    }

    ulfius_add_endpoint_by_val(ctx->uInstance, "GET",
                               "/v1", "/ping", 0,
                               &ws_ping_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "GET",
                              "/v1", "/ping");

    ulfius_add_endpoint_by_val(ctx->uInstance, "GET",
                               "/v1", "/version", 0,
                               &ws_version_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "GET",
                              "/v1", "/version");

    ulfius_add_endpoint_by_val(ctx->uInstance, "GET",
                               "/v1", "/ready", 0,
                               &ws_ready_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "GET",
                              "/v1", "/ready");

    ulfius_add_endpoint_by_val(ctx->uInstance, "GET",
                               "/v1", "/status", 0,
                               &ws_status_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "GET",
                              "/v1", "/status");

    ulfius_add_endpoint_by_val(ctx->uInstance, "POST",
                               "/v1", "/results/ack", 0,
                               &ws_results_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "POST",
                              "/v1", "/results/ack");

    ulfius_add_endpoint_by_val(ctx->uInstance, "POST",
                               "/v1", "/update", 0,
                               &ws_update_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "POST",
                              "/v1", "/update");

    ulfius_add_endpoint_by_val(ctx->uInstance, "GET",
                               "/v1", "/update/:operationId", 0,
                               &ws_update_status_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "GET",
                              "/v1", "/update/:operationId");

    ulfius_add_endpoint_by_val(ctx->uInstance, "POST",
                               "/v1", "/terminate", 0,
                               &ws_terminate_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "POST",
                              "/v1", "/terminate");

    ulfius_add_endpoint_by_val(ctx->uInstance, "POST",
                               "/v1", "/restart", 0,
                               &ws_restart_cb, ctx);
    setup_unsupported_methods(ctx->uInstance, "POST",
                              "/v1", "/restart");

    if (ulfius_start_framework(ctx->uInstance) != U_OK) {
        usys_log_error("web: start failed");
        return false;
    }

    return true;
}

void web_service_stop(StarterContext *ctx) {

    if (!ctx || !ctx->uInstance) {
        return;
    }

    ulfius_stop_framework(ctx->uInstance);
}
