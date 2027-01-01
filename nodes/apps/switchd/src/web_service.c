/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <string.h>
#include <stdlib.h>

#include <jansson.h>

#include "http_status.h"
#include "jserdes.h"
#include "json_types.h"
#include "policy.h"
#include "reconcile.h"
#include "switchd.h"
#include "snapshot.h"
#include "utils.h"
#include "web_service.h"

#include "usys_log.h"

#include "version.h"

static void ws_setup_unsupported_methods(UInst *serviceInst,
                                         const char *allowed,
                                         const char *prefix,
                                         const char *resource) {
    unsigned int priority = !strcmp(resource, "ports/:id") ? 1 : 0;

    if (strcmp(allowed, "GET") != 0) {
        ulfius_add_endpoint_by_val(serviceInst, "GET", prefix, resource, priority,
                                   &web_service_cb_not_allowed,
                                   (void *)allowed);
    }
    if (strcmp(allowed, "POST") != 0) {
        ulfius_add_endpoint_by_val(serviceInst, "POST", prefix, resource, priority,
                                   &web_service_cb_not_allowed,
                                   (void *)allowed);
    }
    if (strcmp(allowed, "PUT") != 0) {
        ulfius_add_endpoint_by_val(serviceInst, "PUT", prefix, resource, priority,
                                   &web_service_cb_not_allowed,
                                   (void *)allowed);
    }
    if (strcmp(allowed, "DELETE") != 0) {
        ulfius_add_endpoint_by_val(serviceInst, "DELETE", prefix, resource, priority,
                                   &web_service_cb_not_allowed,
                                   (void *)allowed);
    }
}

static int ws_reply_text(UResponse *response, int status, const char *body) {
    ulfius_set_string_body_response(response, status, body ? body : "");
    return U_CALLBACK_CONTINUE;
}

static int ws_reply_json(UResponse *response, int status, JsonObj *json) {
    char *body;

    if (json == NULL) {
        ulfius_add_header_to_response(response,
                                      "Content-Type",
                                      "application/json");
        ulfius_set_string_body_response(response, status, "{}");
        return U_CALLBACK_CONTINUE;
    }

    body = json_dumps(json, JSON_INDENT(2));
    json_free(&json);

    if (body == NULL) {
        ulfius_add_header_to_response(response,
                                      "Content-Type",
                                      "application/json");
        ulfius_set_string_body_response(response, status, "{}");
        return U_CALLBACK_CONTINUE;
    }

    ulfius_add_header_to_response(response,
                                  "Content-Type",
                                  "application/json");
    ulfius_set_string_body_response(response, status, body);
    free(body);

    return U_CALLBACK_CONTINUE;
}

static SwitchdContext *ws_ctx(void *epConfig) {
    return (SwitchdContext *)epConfig;
}

static bool ws_loopback(const struct sockaddr *peer) {

    const struct sockaddr_in *v4 = (const struct sockaddr_in *)peer;
    const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)peer;

    if (!peer) {
        return false;
    }
    if (peer->sa_family == AF_INET) {
        return (ntohl(v4->sin_addr.s_addr) >> 24) == 127;
    }
    return peer->sa_family == AF_INET6 &&
           (IN6_IS_ADDR_LOOPBACK(&v6->sin6_addr) ||
            (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr) &&
             v6->sin6_addr.s6_addr[12] == 127));
}

static bool ws_control_authorized(const URequest *request) {

    const char *token = getenv("SWITCHD_CONTROL_TOKEN");
    const char *auth = NULL;
    size_t len = token ? strlen(token) : 0;
    size_t i = 0;
    volatile unsigned char diff = 0;

    if (len < 32 || !request || !request->map_header ||
        !ws_loopback(request->client_address)) {
        return false;
    }
    auth = u_map_get_case(request->map_header, "Authorization");
    if (!auth || strncmp(auth, "Bearer ", 7) || strlen(auth + 7) != len) {
        return false;
    }
    for (i = 0; i < len; i++) {
        diff |= (unsigned char)(auth[7 + i] ^ token[i]);
    }
    return diff == 0;
}

static int ws_policy_reply(UResponse *response,
                           int ret,
                           const char *detail) {
    JsonObj *json = json_object();

    json_object_set_new(json,
                        JTAG_ERROR,
                        json_string(switch_error_to_str(ret)));
    json_object_set_new(json, JTAG_DETAIL, json_string(detail ? detail : ""));

    if (ret == SWITCHD_ERR_STATE) {
        return ws_reply_json(response, HttpStatus_ServiceUnavailable, json);
    }
    if (ret == SWITCHD_ERR_BUSY) {
        return ws_reply_json(response, HttpStatus_Conflict, json);
    }
    if (ret == SWITCHD_ERR_UNSUPPORTED) {
        return ws_reply_json(response, HttpStatus_NotImplemented, json);
    }
    if (ret == SWITCHD_ERR_AUTH) {
        return ws_reply_json(response, HttpStatus_Forbidden, json);
    }
    if (ret == SWITCHD_ERR_INVAL) {
        return ws_reply_json(response, HttpStatus_BadRequest, json);
    }
    if (ret == SWITCHD_ERR_NOTFOUND) {
        return ws_reply_json(response, HttpStatus_NotFound, json);
    }

    return ws_reply_json(response, HttpStatus_InternalServerError, json);
}

typedef JsonObj *(*ViewSerializer)(const SwitchdContext *view);

static int ws_cached(SwitchdContext *ctx, UResponse *response, int status,
                     ViewSerializer serialize) {

    bool withPolicy = serialize == json_serialize_ports ||
                      serialize == switchd_debug_status_json;
    SwitchdContext *view = withPolicy ? snapshot_read_policy(ctx) :
                                       snapshot_read(ctx);
    JsonObj *json = NULL;

    if (view) {
        json = serialize(view);
        free(view);
    }
    if (!json) {
        return ws_reply_json(response, HttpStatus_InternalServerError, NULL);
    }
    return ws_reply_json(response, status, json);
}

static int ws_get_port_id(const URequest *request, uint32_t *portId) {

    const char *value = NULL;
    uint32_t id = 0;

    if (!request || !request->map_url || !portId) {
        return STATUS_NOK;
    }
    value = u_map_get(request->map_url, "id");
    if (!value || !*value || *value == '0') {
        return STATUS_NOK;
    }
    while (*value) {
        if (*value < '0' || *value > '9') {
            return STATUS_NOK;
        }
        id = id * 10 + (uint32_t)(*value++ - '0');
        if (id > SWITCHD_MAX_PORTS) {
            return STATUS_NOK;
        }
    }
    *portId = id;
    return STATUS_OK;
}

int web_service_cb_ping(const URequest *request,
                        UResponse *response,
                        void *epConfig) {
    (void)request;
    (void)epConfig;

    return ws_reply_text(response,
                         HttpStatus_OK,
                         HttpStatusStr(HttpStatus_OK));
}

int web_service_cb_version(const URequest *request,
                           UResponse *response,
                           void *epConfig) {
    (void)request;
    (void)epConfig;

    return ws_reply_text(response, HttpStatus_OK, VERSION);
}

int web_service_cb_ready(const URequest *request,
                         UResponse *response,
                         void *epConfig) {

    SwitchdContext *ctx = snapshot_read(ws_ctx(epConfig));
    JsonObj *json = NULL;
    const char *reason = "switchd is starting";
    int status = HttpStatus_Accepted;
    bool ready = false;

    (void)request;

    if (ctx == NULL) {
        status = HttpStatus_ServiceUnavailable;
        reason = "switchd context unavailable";
    } else if (ctx->op.state == SWITCHD_OP_STATE_FAILED &&
               ctx->op.error != SWITCHD_ERR_AUTH &&
               ctx->op.error != SWITCHD_ERR_BUSY &&
               ctx->op.error != SWITCHD_ERR_INVAL) {
        status = HttpStatus_ServiceUnavailable;
        reason = ctx->op.detail[0] ?
                 ctx->op.detail : "switch operation failed";
    } else if (ctx->fw.state == SWITCHD_FW_FAILED) {
        status = HttpStatus_ServiceUnavailable;
        reason = ctx->fw.detail[0] ?
                 ctx->fw.detail : "firmware update failed";
    } else if (ctx->state == SWITCHD_STATE_READY &&
               ctx->info.reachable) {
        ready = true;
        status = HttpStatus_OK;
        reason = "ready";
    } else if (ctx->state == SWITCHD_STATE_INIT) {
        reason = "switchd is starting";
    } else if (ctx->state == SWITCHD_STATE_BUSY) {
        reason = "switch operation in progress";
    } else if (ctx->state == SWITCHD_STATE_UPDATING ||
               ctx->state == SWITCHD_STATE_RECOVERING) {
        reason = "switch update in progress";
    } else if (ctx->state == SWITCHD_STATE_DEGRADED ||
               ctx->state == SWITCHD_STATE_ERROR ||
               !ctx->info.reachable) {
        status = HttpStatus_ServiceUnavailable;
        reason = ctx->info.reachable ?
                 "required switch readings missing or stale" :
                 "switch unreachable";
    }

    json = json_object();
    if (!json) {
        free(ctx);
        return ws_reply_json(response,
                             HttpStatus_InternalServerError,
                             NULL);
    }

    json_object_set_new(json, "ready", json_boolean(ready));
    if (!ready) {
        json_object_set_new(json, "reason", json_string(reason));
    }

    free(ctx);
    return ws_reply_json(response, status, json);
}

int web_service_cb_get_metrics(const URequest *request,
                               UResponse *response,
                               void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_metrics);
}

int web_service_cb_get_snapshot(const URequest *request,
                               UResponse *response,
                               void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_snapshot);
}

int web_service_cb_get_status(const URequest *request,
                             UResponse *response,
                             void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     switchd_debug_status_json);
}

int web_service_cb_get_switch(const URequest *request,
                              UResponse *response,
                              void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_switch_info);
}

int web_service_cb_get_switch_health(const URequest *request,
                                     UResponse *response,
                                     void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_switch_health);
}

int web_service_cb_get_switch_capabilities(const URequest *request,
                                           UResponse *response,
                                           void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_switch_capabilities);
}

int web_service_cb_get_switch_alarms(const URequest *request,
                                     UResponse *response,
                                     void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_active_alarms);
}

int web_service_cb_get_switch_kpis(const URequest *request,
                                   UResponse *response,
                                   void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_switch_kpis);
}

int web_service_cb_get_ports_policy(const URequest *request,
                                    UResponse *response,
                                    void *epConfig) {

    SwitchdContext *ctx = ws_ctx(epConfig);
    JsonObj *json = NULL;

    (void)request;
    pthread_mutex_lock(&ctx->policyMutex);
    (void)policy_reload_if_changed(ctx);
    json = policy_serialize(ctx);
    pthread_mutex_unlock(&ctx->policyMutex);
    reconcile_status(ctx, json);
    return ws_reply_json(response, HttpStatus_OK, json);
}

int web_service_cb_put_ports_policy(const URequest *request,
                                    UResponse *response,
                                    void *epConfig) {

    SwitchdContext *ctx = ws_ctx(epConfig);
    char err[SWITCHD_OP_DETAIL_LEN] = {0};
    JsonObj *json = NULL;
    int ret = SWITCHD_OK;

    if (!ws_control_authorized(request)) {
        return ws_policy_reply(response, SWITCHD_ERR_AUTH,
                               "trusted local caller required");
    }
    if (!ctx || !request->http_url ||
        strcmp(request->http_url, "/v1/ports/policy")) {
        return ws_policy_reply(response, SWITCHD_ERR_INVAL, "bad policy path");
    }
    if (pthread_mutex_trylock(&ctx->opMutex) != 0) {
        return ws_policy_reply(response, SWITCHD_ERR_BUSY, "operation busy");
    }
    pthread_mutex_lock(&ctx->policyMutex);
    ret = policy_apply_body(ctx, (const char *)request->binary_body,
                            request->binary_body_length, err, sizeof(err));
    if (ret == SWITCHD_OK) {
        json = policy_serialize(ctx);
    }
    pthread_mutex_unlock(&ctx->policyMutex);
    pthread_mutex_unlock(&ctx->opMutex);
    if (ret != SWITCHD_OK) {
        return ws_policy_reply(response, ret, err);
    }

    reconcile_status(ctx, json);
    return ws_reply_json(response, HttpStatus_OK, json);
}

int web_service_cb_get_ports(const URequest *request,
                             UResponse *response,
                             void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_ports);
}

int web_service_cb_get_port(const URequest *request,
                            UResponse *response,
                            void *epConfig) {
    SwitchdContext *ctx;
    SwitchPortState *port;
    uint32_t portId;
    JsonObj *json;

    ctx = ws_ctx(epConfig);
    if (ws_get_port_id(request, &portId) != STATUS_OK) {
        return ws_reply_text(response,
                             HttpStatus_BadRequest,
                             "bad port id");
    }

    ctx = snapshot_read_policy(ctx);
    if (!ctx) {
        return ws_reply_json(response, HttpStatus_InternalServerError, NULL);
    }
    port = switchd_get_port(ctx, portId);
    if (port == NULL) {
        free(ctx);
        return ws_reply_text(response,
                             HttpStatus_NotFound,
                             "port not found");
    }

    json = json_serialize_port_with_policy(ctx, port);
    free(ctx);
    return ws_reply_json(response, HttpStatus_OK, json);
}

int web_service_cb_get_port_kpis(const URequest *request,
                                 UResponse *response,
                                 void *epConfig) {
    return web_service_cb_get_port(request, response, epConfig);
}

static int ws_control(const URequest *request, UResponse *response,
                      SwitchdContext *ctx, SwitchdOperationType type,
                      const char *suffix) {

    SwitchPolicyAction action = SWITCH_POLICY_ACTION_ADMIN_UP;
    char detail[SWITCHD_OP_DETAIL_LEN] = {0};
    char path[SWITCHD_NAME_LEN] = {0};
    int offMs = ctx ? ctx->config.poeCycleMs : 0;
    int64_t cycleId = 0;
    uint32_t portId = 0;
    int ret = SWITCHD_OK;

    if (!ws_control_authorized(request)) {
        return ws_policy_reply(response, SWITCHD_ERR_AUTH,
                               "trusted local caller required");
    }
    if (!ctx || ws_get_port_id(request, &portId) != STATUS_OK) {
        return ws_policy_reply(response, SWITCHD_ERR_INVAL, "bad port id");
    }
    snprintf(path, sizeof(path), "/v1/ports/%u/%s", portId, suffix);
    if (!request->http_url || strcmp(request->http_url, path) ||
        !json_deserialize_port_request(request, type, &action, &offMs,
                                       &cycleId)) {
        return ws_policy_reply(response, SWITCHD_ERR_INVAL,
                               "invalid port request");
    }

    ret = switchd_control(ctx, portId, action, offMs, cycleId,
                          detail, sizeof(detail));
    if (ret != SWITCHD_OK) {
        return ws_policy_reply(response, ret, detail);
    }
    return ws_reply_text(response, HttpStatus_OK, HttpStatusStr(HttpStatus_OK));
}

int web_service_cb_post_port_admin(const URequest *request,
                                   UResponse *response,
                                   void *epConfig) {

    return ws_control(request, response, ws_ctx(epConfig),
                      SWITCHD_OP_PORT_ADMIN_SET, "admin");
}

int web_service_cb_post_port_poe(const URequest *request,
                                 UResponse *response,
                                 void *epConfig) {

    return ws_control(request, response, ws_ctx(epConfig),
                      SWITCHD_OP_PORT_POE_SET, "poe");
}

int web_service_cb_post_port_poe_cycle(const URequest *request,
                                       UResponse *response,
                                       void *epConfig) {

    return ws_control(request, response, ws_ctx(epConfig),
                      SWITCHD_OP_PORT_POE_CYCLE, "poe/cycle");
}

int web_service_cb_get_firmware(const URequest *request,
                                UResponse *response,
                                void *epConfig) {

    (void)request;
    return ws_cached(ws_ctx(epConfig), response, HttpStatus_OK,
                     json_serialize_firmware);
}

int web_service_cb_get_firmware_status(const URequest *request,
                                       UResponse *response,
                                       void *epConfig) {
    return web_service_cb_get_firmware(request, response, epConfig);
}

int web_service_cb_post_firmware_stage(const URequest *request,
                                       UResponse *response,
                                       void *epConfig) {
    SwitchdContext *ctx;
    char path[SWITCHD_STAGE_PATH_LEN];
    char version[SWITCHD_NAME_LEN];
    char sha256[SWITCHD_SHA256_LEN];
    int ret;

    ctx = ws_ctx(epConfig);
    if (!json_deserialize_firmware_stage_request(request,
                                                 path,
                                                 sizeof(path),
                                                 version,
                                                 sizeof(version),
                                                 sha256,
                                                 sizeof(sha256))) {
        return ws_reply_text(response,
                             HttpStatus_BadRequest,
                             "expected path, optional version/sha256");
    }

    ret = switchd_stage_firmware(ctx,
                                 path,
                                 version[0] ? version : NULL,
                                 sha256[0] ? sha256 : NULL);
    if (ret == SWITCHD_ERR_BUSY) {
        return ws_reply_text(response,
                             HttpStatus_Conflict,
                             "operation in progress");
    } else if (ret == SWITCHD_ERR_NOTFOUND) {
        return ws_reply_text(response,
                             HttpStatus_NotFound,
                             "firmware file not readable");
    } else if (ret != SWITCHD_OK) {
        return ws_reply_text(response,
                             HttpStatus_InternalServerError,
                             switch_error_to_str(ret));
    }

    return ws_cached(ctx, response, HttpStatus_Accepted, json_serialize_firmware);
}

int web_service_cb_post_firmware_apply(const URequest *request,
                                       UResponse *response,
                                       void *epConfig) {
    SwitchdContext *ctx;
    int ret;

    (void)request;
    ctx = ws_ctx(epConfig);
    ret = switchd_apply_firmware(ctx);
    if (ret == SWITCHD_ERR_BUSY) {
        return ws_reply_text(response,
                             HttpStatus_Conflict,
                             "operation in progress");
    } else if (ret == SWITCHD_ERR_STATE) {
        return ws_reply_text(response,
                             HttpStatus_Conflict,
                             "firmware is not staged");
    } else if (ret != SWITCHD_OK) {
        return ws_reply_text(response,
                             HttpStatus_InternalServerError,
                             switch_error_to_str(ret));
    }

    return ws_cached(ctx, response, HttpStatus_Accepted, json_serialize_firmware);
}

int web_service_cb_default(const URequest *request,
                           UResponse *response,
                           void *epConfig) {
    (void)request;
    (void)epConfig;

    return ws_reply_text(response,
                         HttpStatus_NotFound,
                         HttpStatusStr(HttpStatus_NotFound));
}

int web_service_cb_not_allowed(const URequest *request,
                               UResponse *response,
                               void *epConfig) {
    (void)request;
    (void)epConfig;

    return ws_reply_text(response,
                         HttpStatus_MethodNotAllowed,
                         HttpStatusStr(HttpStatus_MethodNotAllowed));
}

/* Ulfius also matches /ports/:id for the literal policy resource. */
static int ws_policy_route(const URequest *request, UResponse *response,
                           void *epConfig) {

    if (!strcmp(request->http_verb, "PUT")) {
        web_service_cb_put_ports_policy(request, response, epConfig);
    } else {
        web_service_cb_get_ports_policy(request, response, epConfig);
    }
    return U_CALLBACK_COMPLETE;
}

int web_service_start(SwitchdContext *ctx, UInst *serviceInst) {

    /* Ulfius borrows this address for the lifetime of the service. */
    static struct sockaddr_in address = {0};
    struct sockaddr_in *bindAddress = NULL;

    if (strcmp(ctx->config.httpHost, "0.0.0.0")) {
        address.sin_family = AF_INET;
        address.sin_port = htons(ctx->config.httpPort);
        if (inet_pton(AF_INET, ctx->config.httpHost, &address.sin_addr) != 1) {
            return STATUS_NOK;
        }
        bindAddress = &address;
    }
    if (ulfius_init_instance(serviceInst, ctx->config.httpPort,
                             bindAddress, NULL) != U_OK) {
        return STATUS_NOK;
    }

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/ping",
                               NULL,
                               0,
                               &web_service_cb_ping,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "ping");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/version",
                               NULL,
                               0,
                               &web_service_cb_version,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "version");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/ready",
                               NULL,
                               0,
                               &web_service_cb_ready,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "ready");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/metrics",
                               NULL,
                               0,
                               &web_service_cb_get_metrics,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "metrics");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/snapshot",
                               NULL,
                               0,
                               &web_service_cb_get_snapshot,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "snapshot");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/status",
                               NULL,
                               0,
                               &web_service_cb_get_status,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "status");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/switch",
                               NULL,
                               0,
                               &web_service_cb_get_switch,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "switch");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/switch/health",
                               NULL,
                               0,
                               &web_service_cb_get_switch_health,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1/switch", "health");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/switch/capabilities",
                               NULL,
                               0,
                               &web_service_cb_get_switch_capabilities,
                               ctx);
    ws_setup_unsupported_methods(serviceInst,
                                 "GET",
                                 "/v1/switch",
                                 "capabilities");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/switch/alarms",
                               NULL,
                               0,
                               &web_service_cb_get_switch_alarms,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1/switch", "alarms");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/switch/kpis",
                               NULL,
                               0,
                               &web_service_cb_get_switch_kpis,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1/switch", "kpis");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/ports/policy",
                               NULL,
                               0,
                               &ws_policy_route,
                               ctx);

    ulfius_add_endpoint_by_val(serviceInst,
                               "PUT",
                               "/v1/ports/policy",
                               NULL,
                               0,
                               &ws_policy_route,
                               ctx);

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/ports",
                               NULL,
                               0,
                               &web_service_cb_get_ports,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "ports");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/ports",
                               ":id",
                               1,
                               &web_service_cb_get_port,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "ports/:id");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/ports",
                               ":id/kpis",
                               0,
                               &web_service_cb_get_port_kpis,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "ports/:id/kpis");

    ulfius_add_endpoint_by_val(serviceInst,
                               "POST",
                               "/v1/ports",
                               ":id/admin",
                               0,
                               &web_service_cb_post_port_admin,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "POST", "/v1", "ports/:id/admin");

    ulfius_add_endpoint_by_val(serviceInst,
                               "POST",
                               "/v1/ports",
                               ":id/poe",
                               0,
                               &web_service_cb_post_port_poe,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "POST", "/v1", "ports/:id/poe");

    ulfius_add_endpoint_by_val(serviceInst,
                               "POST",
                               "/v1/ports",
                               ":id/poe/cycle",
                               0,
                               &web_service_cb_post_port_poe_cycle,
                               ctx);
    ws_setup_unsupported_methods(serviceInst,
                                 "POST",
                                 "/v1",
                                 "ports/:id/poe/cycle");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/firmware",
                               NULL,
                               0,
                               &web_service_cb_get_firmware,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1", "firmware");

    ulfius_add_endpoint_by_val(serviceInst,
                               "GET",
                               "/v1/firmware/status",
                               NULL,
                               0,
                               &web_service_cb_get_firmware_status,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "GET", "/v1/firmware", "status");

    ulfius_add_endpoint_by_val(serviceInst,
                               "POST",
                               "/v1/firmware/stage",
                               NULL,
                               0,
                               &web_service_cb_post_firmware_stage,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "POST", "/v1/firmware", "stage");

    ulfius_add_endpoint_by_val(serviceInst,
                               "POST",
                               "/v1/firmware/apply",
                               NULL,
                               0,
                               &web_service_cb_post_firmware_apply,
                               ctx);
    ws_setup_unsupported_methods(serviceInst, "POST", "/v1/firmware", "apply");

    if (ulfius_set_default_endpoint(serviceInst,
                                    &web_service_cb_default,
                                    ctx) != U_OK) {
        usys_log_error("Failed to set default endpoint");
        ulfius_clean_instance(serviceInst);
        return STATUS_NOK;
    }

    if (ulfius_start_framework(serviceInst) != U_OK) {
        ulfius_clean_instance(serviceInst);
        return STATUS_NOK;
    }

    usys_log_debug("%s web service listening on %s:%d",
                   SERVICE_NAME,
                   ctx->config.httpHost,
                   ctx->config.httpPort);

    return STATUS_OK;
}

void web_service_stop(UInst *serviceInst) {
    if (serviceInst == NULL) {
        return;
    }

    ulfius_stop_framework(serviceInst);
    ulfius_clean_instance(serviceInst);
}
