/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <string.h>

#include "batteryd.h"
#include "web_service.h"
#include "version.h"

static const char *const paths[] = {
    [RESOURCE_PING] = "/ping",
    [RESOURCE_VERSION] = "/version",
    [RESOURCE_STATUS] = "/status",
    [RESOURCE_SNAPSHOT] = "/snapshot",
    [RESOURCE_METRICS] = "/metrics",
    [RESOURCE_LIMITS] = "/limits",
    [RESOURCE_ALARMS] = "/alarms",
    [RESOURCE_DIAGNOSTICS] = "/diagnostics"
};

static int serve(const struct _u_request *request, struct _u_response *response,
                 void *context) {

    WebService *service = context;
    BatterySnapshot snap = {0};
    json_t *body = NULL;
    Resource resource = RESOURCE_PING;
    const char *path = request->url_path;
    const size_t prefix = sizeof(URL_PREFIX) - 1;
    int result = 0;

    if (path && !strncmp(path, URL_PREFIX, prefix)) {
        for (resource = RESOURCE_PING; resource < RESOURCE_COUNT; resource++) {
            if (!strcmp(path + prefix, paths[resource])) {
                break;
            }
        }
    } else {
        resource = RESOURCE_COUNT;
    }

    ulfius_add_header_to_response(response, "Cache-Control", "no-store");
    if (resource == RESOURCE_COUNT) {
        ulfius_set_string_body_response(response, 404, "Not Found");
    } else if (strcmp(request->http_verb, "GET")) {
        ulfius_add_header_to_response(response, "Allow", "GET");
        ulfius_set_string_body_response(response, 405, "Method Not Allowed");
    } else if (resource == RESOURCE_PING) {
        ulfius_set_string_body_response(response, 200, "OK");
    } else if (resource == RESOURCE_VERSION) {
        ulfius_set_string_body_response(response, 200, VERSION);
    } else {
        metrics_store_get(service->store, &snap);
        body = json_serialize_battery(resource, &snap, service->config,
                                      service->notifications);
        result = body ? ulfius_set_json_body_response(response, 200, body) :
                 U_ERROR;
        json_decref(body);
        if (result != U_OK) {
            ulfius_set_string_body_response(response, 500,
                                            "Snapshot unavailable");
        }
    }
    return U_CALLBACK_CONTINUE;
}

int web_service_start(WebService *service) {

    struct _u_instance *instance = &service->instance;
    Config *config = service->config;

    if (ulfius_init_instance(instance, config->listenPort,
                             &config->address, NULL) != U_OK) {
        return -1;
    }

    instance->max_post_body_size = 1024;
    if (ulfius_set_default_endpoint(instance, serve, service) != U_OK ||
        ulfius_add_endpoint_by_val(instance, "GET", URL_PREFIX, "/:resource",
                                   0, serve, service) != U_OK ||
        ulfius_start_framework(instance) != U_OK) {
        ulfius_clean_instance(instance);
        return -1;
    }
    return 0;
}

void web_service_stop(WebService *service) {

    ulfius_stop_framework(&service->instance);
    ulfius_clean_instance(&service->instance);
}
