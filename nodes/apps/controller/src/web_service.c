/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <string.h>
#include <strings.h>

#include <ulfius.h>
#include <jansson.h>

#include "web_service.h"
#include "web_client.h"
#include "jserdes.h"
#include "http_status.h"
#include "usys_log.h"

#include "version.h"

#define FW_REQUEST_LIMIT 128

static void setup_unsupported_methods(UInst *instance, const char *allowed,
                                      const char *prefix, const char *resource) {

    if (strcmp(allowed, "GET") != 0) {
        ulfius_add_endpoint_by_val(instance, "GET", prefix, resource, 0,
                                   &web_service_cb_not_allowed, (void *)allowed);
    }
    if (strcmp(allowed, "POST") != 0) {
        ulfius_add_endpoint_by_val(instance, "POST", prefix, resource, 0,
                                   &web_service_cb_not_allowed, (void *)allowed);
    }
    if (strcmp(allowed, "PUT") != 0) {
        ulfius_add_endpoint_by_val(instance, "PUT", prefix, resource, 0,
                                   &web_service_cb_not_allowed, (void *)allowed);
    }
    if (strcmp(allowed, "DELETE") != 0) {
        ulfius_add_endpoint_by_val(instance, "DELETE", prefix, resource, 0,
                                   &web_service_cb_not_allowed, (void *)allowed);
    }
}

static int respond_json(UResponse *response, int status, json_t *obj) {
    char *body;

    if (!obj) {
        ulfius_add_header_to_response(response, "Content-Type", "application/json");
        ulfius_set_string_body_response(response, status, "{}");
        return U_CALLBACK_CONTINUE;
    }

    body = json_dumps(obj, JSON_INDENT(2));
    json_decref(obj);

    if (!body) {
        ulfius_add_header_to_response(response, "Content-Type", "application/json");
        ulfius_set_string_body_response(response, status, "{}");
        return U_CALLBACK_CONTINUE;
    }

    ulfius_add_header_to_response(response, "Content-Type", "application/json");
    ulfius_set_string_body_response(response, status, body);
    free(body);

    return U_CALLBACK_CONTINUE;
}

int web_service_cb_get_ping(const URequest *request, UResponse *response,
                            void *user_data) {
    (void)request;
    (void)user_data;

    ulfius_set_string_body_response(response,
                                    HttpStatus_OK,
                                    HttpStatusStr(HttpStatus_OK));
    return U_CALLBACK_CONTINUE;
}

int web_service_cb_get_version(const URequest *request, UResponse *response,
                               void *user_data) {
    (void)request;
    (void)user_data;

    ulfius_set_string_body_response(response,
                                    HttpStatus_OK,
                                    VERSION);
    return U_CALLBACK_CONTINUE;
}

int web_service_cb_get_status(const URequest *request, UResponse *response,
                              void *user_data) {
    EpCtx *ctx = user_data;
    MetricsSnapshot snap = {0};
    uint64_t dropped = 0;
    uint64_t failed = 0;
    json_t *obj = NULL;
    json_t *diagnostics = NULL;

    (void)request;

    if (!ctx || !ctx->store || !ctx->config) {
        ulfius_set_string_body_response(response, HttpStatus_InternalServerError,
                                        HttpStatusStr(HttpStatus_InternalServerError));
        return U_CALLBACK_CONTINUE;
    }

    metrics_store_get(ctx->store, &snap);
    obj = json_serialize_status(&snap);
    diagnostics = json_object_get(obj, "diagnostics");
    notifications_stats(&dropped, &failed);
    json_object_set_new(diagnostics, "serial_port", json_string(ctx->config->serialPort));
    json_object_set_new(diagnostics, "notifications_dropped", json_integer(dropped));
    json_object_set_new(diagnostics, "notifications_failed", json_integer(failed));

    return respond_json(response, HttpStatus_OK, obj);
}

int web_service_cb_get_metrics(const URequest *request, UResponse *response,
                               void *user_data) {
    EpCtx *ctx = (EpCtx *)user_data;
    MetricsSnapshot snap;
    const char *node_id;

    (void)request;

    if (!ctx || !ctx->store) {
        ulfius_set_string_body_response(response,
                                        HttpStatus_InternalServerError,
                                        HttpStatusStr(HttpStatus_InternalServerError));
        return U_CALLBACK_CONTINUE;
    }

    metrics_store_get(ctx->store, &snap);
    node_id = ctx->config ? ctx->config->nodeId : NULL;

    return respond_json(response,
                        HttpStatus_OK,
                        json_serialize_metrics(&snap, node_id));
}

int web_service_cb_get_alarms(const URequest *request, UResponse *response,
                              void *user_data) {
    EpCtx *ctx = (EpCtx *)user_data;
    AlarmRecord history[64] = {0};
    MetricsSnapshot snap = {0};
    json_t *obj = NULL;
    int count = 0;
    int active = 0;
    int i = 0;

    (void)request;

    if (!ctx || !ctx->store) {
        ulfius_set_string_body_response(response,
                                        HttpStatus_InternalServerError,
                                        HttpStatusStr(HttpStatus_InternalServerError));
        return U_CALLBACK_CONTINUE;
    }

    metrics_store_get(ctx->store, &snap);
    count = metrics_store_get_alarm_history(ctx->store, history, 64);

    for (i = 0; i < ALARM_MAX; i++) {
        if (snap.alarms[i].active) {
            snap.alarms[active++] = snap.alarms[i];
        }
    }

    obj = json_object();
    json_object_set_new(obj, "active", json_serialize_alarms(snap.alarms, active));
    json_object_set_new(obj, "history", json_serialize_alarms(history, count));

    return respond_json(response, HttpStatus_OK, obj);
}

/* Preserve request validation and HTTP 501 without sharing the serial handle. */
static int unsupported_control(const URequest *request, UResponse *response,
                               bool relay) {

    json_t *body = NULL;
    json_error_t error = {0};
    double voltage = 0.0;
    bool state = false;
    int result = 0;
    const char *message = NULL;

    body = ulfius_get_json_body_request(request, &error);
    if (!body) {
        ulfius_set_string_body_response(response, HttpStatus_BadRequest, "Invalid JSON");
        return U_CALLBACK_CONTINUE;
    }

    if (relay) {
        result = json_deserialize_relay_request(body, &state);
        message = "Missing 'state'";
    } else {
        result = json_deserialize_voltage_request(body, &voltage);
        message = "Missing 'voltage_v'";
    }
    json_decref(body);

    if (result != 0) {
        ulfius_set_string_body_response(response, HttpStatus_BadRequest, message);
    } else {
        ulfius_set_string_body_response(response, HttpStatus_NotImplemented,
                                        HttpStatusStr(HttpStatus_NotImplemented));
    }
    return U_CALLBACK_CONTINUE;
}

int web_service_cb_put_absorption(const URequest *request, UResponse *response,
                                  void *user_data) {

    (void)user_data;
    return unsupported_control(request, response, false);
}

int web_service_cb_put_float(const URequest *request, UResponse *response,
                             void *user_data) {

    (void)user_data;
    return unsupported_control(request, response, false);
}

int web_service_cb_post_relay(const URequest *request, UResponse *response,
                              void *user_data) {

    (void)user_data;
    return unsupported_control(request, response, true);
}

int web_service_cb_default(const URequest *request,
                           UResponse *response,
                           void *user_data) {
    (void)request;
    (void)user_data;

    ulfius_set_string_body_response(response,
                                    HttpStatus_NotFound,
                                    HttpStatusStr(HttpStatus_NotFound));
    return U_CALLBACK_CONTINUE;
}

int web_service_cb_not_allowed(const URequest *request, UResponse *response,
                               void *user_data) {
    (void)request;
    (void)user_data;

    ulfius_set_string_body_response(response,
                                    HttpStatus_MethodNotAllowed,
                                    HttpStatusStr(HttpStatus_MethodNotAllowed));
    return U_CALLBACK_CONTINUE;
}

/* Use the socket peer, never a forwarded client address. */
static bool local_peer(const struct sockaddr *peer) {

    const struct sockaddr_in *v4 = (const struct sockaddr_in *)peer;
    const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)peer;

    if (!peer) {
        return false;
    }
    if (peer->sa_family == AF_INET) {
        return (ntohl(v4->sin_addr.s_addr) >> 24) == 127;
    }
    if (peer->sa_family != AF_INET6) {
        return false;
    }

    return IN6_IS_ADDR_LOOPBACK(&v6->sin6_addr) ||
           (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr) && v6->sin6_addr.s6_addr[12] == 127);
}

static bool has_query(const URequest *request) {

    return (request->map_url && u_map_count(request->map_url) != 0) ||
           (request->http_url && strchr(request->http_url, '?'));
}

static int get_firmware(const URequest *request, UResponse *response, void *userData) {

    EpCtx *ctx = userData;

    if (!ctx || !ctx->firmware) {
        return respond_json(response, HttpStatus_ServiceUnavailable,
                            json_pack("{s:s}", "reason", "unavailable"));
    }
    if (has_query(request) || request->binary_body_length) {
        return respond_json(response, HttpStatus_BadRequest,
                            json_pack("{s:s}", "reason", "invalid_request"));
    }

    return respond_json(response, HttpStatus_OK, firmware_status(ctx->firmware));
}

static bool firmware_body(const URequest *request, FirmwareAction action,
                          json_int_t *id) {

    const char *type = u_map_get_case(request->map_header, "Content-Type");
    json_t *body = NULL;
    bool valid = false;

    if (has_query(request) || !request->binary_body ||
        !request->binary_body_length || request->binary_body_length > FW_REQUEST_LIMIT) {
        return false;
    }
    if (!type || (strcasecmp(type, "application/json") &&
                  strcasecmp(type, "application/json; charset=utf-8") &&
                  strcasecmp(type, "application/json;charset=utf-8"))) {
        return false;
    }

    body = json_loadb(request->binary_body, request->binary_body_length,
                      JSON_REJECT_DUPLICATES, NULL);
    if (action == FW_PROBE) {
        valid = json_is_object(body) && json_object_size(body) == 0;
    } else {
        valid = json_unpack(body, "{s:I!}", "job_id", id) == 0 && *id > 0;
    }
    json_decref(body);
    return valid;
}

static int post_firmware(const URequest *request, UResponse *response,
                         EpCtx *ctx, FirmwareAction action) {

    const char *auth = NULL;
    const char *reason = "unavailable";
    int status = HttpStatus_ServiceUnavailable;
    json_int_t id = 0;

    if (request->map_header && local_peer(request->client_address)) {
        auth = u_map_get_case(request->map_header, "Authorization");
    }

    if (!ctx || !ctx->firmware) {
        status = HttpStatus_ServiceUnavailable;
    } else if (!auth || !firmware_authenticated(ctx->firmware->dir, auth)) {
        status = HttpStatus_Forbidden;
        reason = "local_auth_required";
    } else if (!firmware_body(request, action, &id)) {
        status = HttpStatus_BadRequest;
        reason = "invalid_request";
    } else {
        status = firmware_request(ctx->firmware, action, id, &reason);
    }

    return respond_json(response, status, json_pack("{s:s}", "reason", reason));
}

static int prepare_firmware(const URequest *request, UResponse *response,
                            void *userData) {

    return post_firmware(request, response, userData, FW_PREPARE);
}

static int apply_firmware(const URequest *request, UResponse *response,
                          void *userData) {

    return post_firmware(request, response, userData, FW_APPLY);
}

static int probe_firmware(const URequest *request, UResponse *response,
                          void *userData) {

    return post_firmware(request, response, userData, FW_PROBE);
}

static void register_endpoints(UInst *inst, EpCtx *ctx) {
    ulfius_add_endpoint_by_val(inst, "GET", URL_PREFIX, API_RES_EP("ping"), 0,
                               &web_service_cb_get_ping, ctx);
    setup_unsupported_methods(inst, "GET", URL_PREFIX, API_RES_EP("ping"));

    ulfius_add_endpoint_by_val(inst, "GET", URL_PREFIX, API_RES_EP("version"), 0,
                               &web_service_cb_get_version, ctx);
    setup_unsupported_methods(inst, "GET", URL_PREFIX, API_RES_EP("version"));

    ulfius_add_endpoint_by_val(inst, "GET", URL_PREFIX, API_RES_EP("status"), 0,
                               &web_service_cb_get_status, ctx);
    setup_unsupported_methods(inst, "GET", URL_PREFIX, API_RES_EP("status"));

    ulfius_add_endpoint_by_val(inst, "GET", URL_PREFIX, API_RES_EP("metrics"), 0,
                               &web_service_cb_get_metrics, ctx);
    setup_unsupported_methods(inst, "GET", URL_PREFIX, API_RES_EP("metrics"));

    ulfius_add_endpoint_by_val(inst, "GET", URL_PREFIX, API_RES_EP("alarms"), 0,
                               &web_service_cb_get_alarms, ctx);
    setup_unsupported_methods(inst, "GET", URL_PREFIX, API_RES_EP("alarms"));

    ulfius_add_endpoint_by_val(inst, "GET", URL_PREFIX, API_RES_EP("firmware"), 0,
                               &get_firmware, ctx);
    setup_unsupported_methods(inst, "GET", URL_PREFIX, API_RES_EP("firmware"));

    ulfius_add_endpoint_by_val(inst, "GET", URL_PREFIX, API_RES_EP("firmware/status"), 0,
                               &get_firmware, ctx);
    setup_unsupported_methods(inst, "GET", URL_PREFIX, API_RES_EP("firmware/status"));

    ulfius_add_endpoint_by_val(inst, "POST", URL_PREFIX, API_RES_EP("firmware/prepare"), 0,
                               &prepare_firmware, ctx);
    setup_unsupported_methods(inst, "POST", URL_PREFIX, API_RES_EP("firmware/prepare"));

    ulfius_add_endpoint_by_val(inst, "POST", URL_PREFIX, API_RES_EP("firmware/apply"), 0,
                               &apply_firmware, ctx);
    setup_unsupported_methods(inst, "POST", URL_PREFIX, API_RES_EP("firmware/apply"));

    ulfius_add_endpoint_by_val(inst, "POST", URL_PREFIX, API_RES_EP("firmware/probe"), 0,
                               &probe_firmware, ctx);
    setup_unsupported_methods(inst, "POST", URL_PREFIX, API_RES_EP("firmware/probe"));

    ulfius_add_endpoint_by_val(inst, "PUT", URL_PREFIX, API_RES_EP("absorption"), 0,
                               &web_service_cb_put_absorption, ctx);
    setup_unsupported_methods(inst, "PUT", URL_PREFIX, API_RES_EP("absorption"));

    ulfius_add_endpoint_by_val(inst, "PUT", URL_PREFIX, API_RES_EP("float"), 0,
                               &web_service_cb_put_float, ctx);
    setup_unsupported_methods(inst, "PUT", URL_PREFIX, API_RES_EP("float"));

    ulfius_add_endpoint_by_val(inst, "POST", URL_PREFIX, API_RES_EP("relay"), 0,
                               &web_service_cb_post_relay, ctx);
    setup_unsupported_methods(inst, "POST", URL_PREFIX, API_RES_EP("relay"));

    ulfius_set_default_endpoint(inst, &web_service_cb_default, ctx);
}

int web_service_start(const Config *config, UInst *inst, EpCtx *ctx) {

    struct sockaddr_in *address = NULL;
#if CONTROLLER_VENDOR_TEST == 1
    static struct sockaddr_in loopback = {0};
#endif

    if (!config || !inst || !ctx) return -1;

#if CONTROLLER_VENDOR_TEST == 1
    loopback.sin_family = AF_INET;
    loopback.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    loopback.sin_port = htons(config->listenPort);
    address = &loopback;
#endif

    if (ulfius_init_instance(inst, config->listenPort, address, NULL) != U_OK) {
        usys_log_error("web_service: failed to init ulfius instance");
        return -1;
    }

    u_map_put(inst->default_headers, "Access-Control-Allow-Origin", "*");

    register_endpoints(inst, ctx);

    if (ulfius_start_framework(inst) != U_OK) {
        usys_log_error("web_service: failed to start framework");
        ulfius_stop_framework(inst);
        ulfius_clean_instance(inst);
        return -1;
    }

    usys_log_info("web_service: listening on %s:%d",
                  config->listenAddr, config->listenPort);
    return 0;
}

void web_service_stop(UInst *inst) {
    if (!inst) return;

    ulfius_stop_framework(inst);
    ulfius_clean_instance(inst);
}
