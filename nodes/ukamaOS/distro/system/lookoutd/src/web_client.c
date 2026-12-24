/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "lookout.h"
#include "web_client.h"
#include "jserdes.h"
#include "json_types.h"
#include "http_status.h"

#include "usys_log.h"
#include "usys_mem.h"
#include "usys_string.h"
#include "usys_file.h"

/* implemented in resources.c */
extern int    get_memory_usage(int pid);
extern int    get_disk_usage(int pid);
extern double get_cpu_usage(int pid);

static int wc_send_http_request(URequest* httpReq, UResponse** httpResp) {

    int ret = STATUS_NOK;

    *httpResp = (UResponse *)usys_calloc(1, sizeof(UResponse));
    if (! (*httpResp)) {
        usys_log_error("Error allocating memory of size: %lu for http response",
                       sizeof(UResponse));
        return STATUS_NOK;
    }

    if (ulfius_init_response(*httpResp)) {
        usys_log_error("Error initializing new http response.");
        return STATUS_NOK;
    }

    ret = ulfius_send_http_request(httpReq, *httpResp);
    if (ret != STATUS_OK) {
        usys_log_error("Web client failed to send %s web request to %s",
                       httpReq->http_verb,
                       httpReq->http_url);
    }

    return ret;
}

static URequest* wc_create_http_request(char* url,
                                        char* method,
                                        char* body) {

    JsonObj *jBody = NULL;
    URequest* httpReq = NULL;

    httpReq = (URequest *)usys_calloc(1, sizeof(URequest));
    if (!httpReq) {
        usys_log_error("Error allocating memory of size: %lu for http Request",
                       sizeof(URequest));
        return NULL;
    }

    if (ulfius_init_request(httpReq)) {
        usys_log_error("Error initializing new http request.");
        usys_free(httpReq);
        return NULL;
    }

    ulfius_set_request_properties(httpReq,
                                  U_OPT_HTTP_VERB, method,
                                  U_OPT_HTTP_URL, url,
                                  U_OPT_HEADER_PARAMETER, "User-Agent",
                                  SERVICE_NAME,
                                  U_OPT_TIMEOUT, 20,
                                  U_OPT_NONE);

    if (body) {
        jBody = json_loads(body, JSON_DECODE_ANY, NULL);
        if (STATUS_OK != ulfius_set_json_body_request(httpReq, jBody)) {
            ulfius_clean_request(httpReq);
            json_decref(jBody);
            usys_free(httpReq);
            return NULL;
        }
    }

    json_decref(jBody);
    return httpReq;
}

static int wc_send_request_raw(char *url,
                               char *method,
                               char *body,
                               long *httpStatus,
                               char **respBody) {

    int ret = STATUS_NOK;

    UResponse *httpResp = NULL;
    URequest  *httpReq  = NULL;

    if (httpStatus) *httpStatus = 0;
    if (respBody)   *respBody   = NULL;

    httpReq = wc_create_http_request(url, method, body);
    if (!httpReq) {
        return STATUS_NOK;
    }

    ret = wc_send_http_request(httpReq, &httpResp);
    if (ret != STATUS_OK) {
        usys_log_error("Failed to send http request.");
        goto cleanup;
    }

    if (httpStatus) {
        *httpStatus = httpResp->status;
    }

    if (respBody && httpResp->binary_body && httpResp->binary_body_length > 0) {
        *respBody = (char *)usys_calloc(1, httpResp->binary_body_length + 1);
        if (*respBody) {
            memcpy(*respBody,
                   httpResp->binary_body,
                   httpResp->binary_body_length);
            (*respBody)[httpResp->binary_body_length] = '\0';
        }
    }

cleanup:
    if (httpReq) {
        ulfius_clean_request(httpReq);
        usys_free(httpReq);
    }

    if (httpResp) {
        ulfius_clean_response(httpResp);
        usys_free(httpResp);
    }

    return ret;
}

static int wc_send_request(char *url,
                           char *method,
                           char *body,
                           char **buffer) {

    int ret = STATUS_NOK;

    JsonObj   *json = NULL;
    JsonErrObj jErr;
    UResponse *httpResp = NULL;
    URequest  *httpReq = NULL;

    httpReq = wc_create_http_request(url, method, body);
    if (!httpReq) {
        return STATUS_NOK;
    }

    ret = wc_send_http_request(httpReq, &httpResp);
    if (ret != STATUS_OK) {
        usys_log_error("Failed to send http request.");
        goto cleanup;
    }

    if (httpResp->status == HttpStatus_OK ||
        httpResp->status == HttpStatus_Created) {
        json = ulfius_get_json_body_response(httpResp, &jErr);
        if (json) {
            *buffer = json_dumps(json, 0);
            ret = STATUS_OK;
        }
    } else {
        *buffer = NULL;
        ret = STATUS_NOK;
    }

    json_decref(json);

cleanup:
    if (httpReq) {
        ulfius_clean_request(httpReq);
        usys_free(httpReq);
    }

    if (httpResp) {
        ulfius_clean_response(httpResp);
        usys_free(httpResp);
    }

    return ret;
}

static int wc_read_from_local_service(Config* config,
                                      int service,
                                      char **buffer) {

    int ret = STATUS_NOK;
    char url[MAX_BUFFER] = {0};

    if (service == SERVICE_NODED) {
        sprintf(url, "http://%s:%d/%s",
                DEF_NODED_HOST,
                config->nodedPort,
                DEF_NODED_EP);
    } else if (service == SERVICE_STARTERD) {
        sprintf(url, "http://%s:%d/%s",
                DEF_STARTERD_HOST,
                config->starterdPort,
                DEF_STARTERD_EP);
    }

    ret = wc_send_request(url, "GET", NULL, buffer);

    if (ret) {
        usys_log_error("failed to parse response from local service");
        return ret;
    }

    return ret;
}

int get_nodeid_from_noded(Config *config) {

    int     ret     = STATUS_OK;
    char    *buffer = NULL;
    JsonObj *json   = NULL;

    if (wc_read_from_local_service(config, SERVICE_NODED, &buffer)) {
        usys_log_error("Error reading NodeID from noded.d");
        return STATUS_NOK;
    }

    json = json_loads(buffer, JSON_DECODE_ANY, NULL);
    if (json_deserialize_node_id(&config->nodeID, json) == USYS_FALSE) {
        usys_log_error("Failed to parse NodeInfo response from noded.");
        ret = STATUS_NOK;
    }

    usys_log_info("lookout.d: Node ID: %s", config->nodeID);

    json_decref(json);
    usys_free(buffer);

    return ret;
}

static int get_capps_from_supervisord(Config *config, CappList **cappList) {

    FILE *fp = NULL;
    char line[512];
    char procName[128];
    char procState[32];
    int  pid = 0;

    const char *ukamaStatus = "Unknown";

    fp = popen("supervisorctl status", "r");
    if (fp == NULL) {
        usys_log_error("Failed to run supervisorctl");
        return STATUS_NOK;
    }

    while (fgets(line, sizeof(line), fp)) {

        memset(procName, 0, sizeof(procName));
        memset(procState, 0, sizeof(procState));
        pid = 0;
        ukamaStatus = "Unknown";

        if (sscanf(line, "%127s %31s pid %d",
                   procName,
                   procState,
                   &pid) < 2) {
            continue;
        }

        if (strstr(procName, "_latest") == NULL) {
            continue;
        }

        if (strcmp(procState, "RUNNING") == 0) {
            ukamaStatus = "Active";
        } else if (strcmp(procState, "STARTING") == 0) {
            ukamaStatus = "Pending";
        } else if (strcmp(procState, "STOPPED") == 0) {
            ukamaStatus = "Pending";
            pid = 0;
        } else if (strcmp(procState, "EXITED") == 0 ||
                   strcmp(procState, "FATAL") == 0) {
            ukamaStatus = "Failure";
            pid = 0;
        }

        add_capp_to_list(cappList,
                         "system",
                         procName,
                         "latest",
                         ukamaStatus,
                         pid);
    }

    pclose(fp);
    usys_log_debug("Received capps from supervisord");

    return STATUS_OK;
}

static int wc_get_json_from_service(int port,
                                    const char *path,
                                    JsonObj **out) {

    int ret = STATUS_NOK;
    long status = 0;

    char url[MAX_BUFFER] = {0};
    char *body = NULL;

    JsonErrObj jErr;

    if (out == NULL || port <= 0 || path == NULL) {
        return STATUS_NOK;
    }

    *out = NULL;

    snprintf(url, sizeof(url), "http://localhost:%d%s", port, path);

    ret = wc_send_request_raw(url, "GET", NULL, &status, &body);
    if (ret != STATUS_OK || status != HttpStatus_OK || body == NULL) {
        usys_log_error("Failed to read %s", url);
        usys_free(body);
        return STATUS_NOK;
    }

    memset(&jErr, 0, sizeof(JsonErrObj));
    *out = json_loads(body, JSON_DECODE_ANY, &jErr);
    usys_free(body);

    if (*out == NULL) {
        usys_log_error("Failed to parse response from %s", url);
        return STATUS_NOK;
    }

    return STATUS_OK;
}

static bool wc_json_bool(JsonObj *json, const char *key, bool defVal) {

    JsonObj *entry = NULL;

    if (json == NULL || key == NULL) {
        return defVal;
    }

    entry = json_object_get(json, key);
    if (!json_is_boolean(entry)) {
        return defVal;
    }

    return json_boolean_value(entry) ? true : false;
}

static double wc_json_num(JsonObj *json, const char *key, double defVal) {

    JsonObj *entry = NULL;

    if (json == NULL || key == NULL) {
        return defVal;
    }

    entry = json_object_get(json, key);
    if (!json_is_number(entry)) {
        return defVal;
    }

    return json_number_value(entry);
}

static int get_capps_from_starterd(Config *config,
                                   CappList **cappList,
                                   StarterStatusData *starter) {

    int     ret     = STATUS_OK;
    char    *buffer = NULL;
    JsonObj *json   = NULL;

    if (starter) {
        memset(starter, 0, sizeof(StarterStatusData));
    }

    if (wc_read_from_local_service(config, SERVICE_STARTERD, &buffer)) {
        usys_log_error("Error reading status from starter.d");
        return STATUS_NOK;
    }

    usys_log_debug("%s: starter status: %s", SERVICE_NAME, buffer);

    json = json_loads(buffer, JSON_DECODE_ANY, NULL);
    if (json == NULL) {
        usys_log_error("Failed to parse starter.d status");
        usys_free(buffer);
        return STATUS_NOK;
    }

    if (json_deserialize_capps(cappList, json) == USYS_FALSE) {
        usys_log_error("Failed to parse apps response from starter.d");
        ret = STATUS_NOK;
    }

    if (starter) {
        json_deserialize_starter_status(starter, json);
    }

    json_decref(json);
    usys_free(buffer);

    return ret;
}

static void wc_free_capp_list(CappList *list) {

    CappList *ptr  = NULL;
    CappList *next = NULL;

    for (ptr = list; ptr; ptr = next) {
        next = ptr->next;

        if (ptr->capp) {
            usys_free(ptr->capp->space);
            usys_free(ptr->capp->name);
            usys_free(ptr->capp->tag);

            if (ptr->capp->runtime) {
                usys_free(ptr->capp->runtime->status);
                usys_free(ptr->capp->runtime);
            }

            usys_free(ptr->capp);
        }

        usys_free(ptr);
    }
}

static char *wc_json_dup_string(JsonObj *json, const char *key) {

    JsonObj *entry    = NULL;
    const char *value = NULL;

    if (json == NULL || key == NULL) {
        return NULL;
    }

    entry = json_object_get(json, key);
    if (entry == NULL || !json_is_string(entry)) {
        return NULL;
    }

    value = json_string_value(entry);
    if (value == NULL) {
        return NULL;
    }

    return strdup(value);
}


static char *read_device_state_field(const char *field) {

    int port = 0;
    JsonObj *json = NULL;
    char *value = NULL;

    if (!field) return NULL;

    port = usys_find_service_port(SERVICE_DEVICE);
    if (port <= 0) {
        return NULL;
    }

    if (wc_get_json_from_service(port, "/v1/state", &json) != STATUS_OK) {
        return NULL;
    }

    value = wc_json_dup_string(json, field);
    json_decref(json);

    return value;
}

static void wc_free_starter_data(StarterStatusData *starter) {

    if (!starter) return;

    usys_free(starter->state);
    json_decref(starter->update);
    json_decref(starter->repair);
    memset(starter, 0, sizeof(StarterStatusData));
}

static void wc_free_power_data(PowerStatusData *power) {

    if (!power) return;

    usys_free(power->board);
    usys_free(power->reason);
    memset(power, 0, sizeof(PowerStatusData));
}

static void wc_free_gps_data(GPSClientData *gps) {

    if (!gps) return;

    usys_free(gps->coordinates);
    usys_free(gps->time);
    memset(gps, 0, sizeof(GPSClientData));
}

static void wc_free_radio_data(RadioStatusData *radio) {

    if (!radio) return;

    usys_free(radio->state);
    memset(radio, 0, sizeof(RadioStatusData));
}

static void wc_free_cellular_data(CellularStatusData *cellular) {

    if (!cellular) return;

    usys_free(cellular->service);
    usys_free(cellular->error);
    memset(cellular, 0, sizeof(CellularStatusData));
}

static void wc_free_switch_data(SwitchStatusData *sw) {

    if (!sw) return;

    json_decref(sw->status);
    json_decref(sw->policy);
    json_decref(sw->ports);
    memset(sw, 0, sizeof(SwitchStatusData));
}

static void wc_free_controller_data(ControllerStatusData *controller) {

    if (!controller) return;

    json_decref(controller->status);
    memset(controller, 0, sizeof(ControllerStatusData));
}

static void wc_free_backhaul_data(BackhaulStatusData *backhaul) {

    if (!backhaul) return;

    json_decref(backhaul->status);
    memset(backhaul, 0, sizeof(BackhaulStatusData));
}

static void wc_free_fem_data(FemStatusData *fem) {

    if (!fem) return;

    json_decref(fem->status);
    memset(fem, 0, sizeof(FemStatusData));
}

static void wc_free_status_data(LookoutStatusData *status) {

    if (!status) return;

    wc_free_starter_data(&status->starter);
    wc_free_power_data(&status->power);
    wc_free_gps_data(&status->gps);
    wc_free_radio_data(&status->radio);
    wc_free_cellular_data(&status->cellular);
    wc_free_switch_data(&status->sw);
    wc_free_controller_data(&status->controller);
    wc_free_backhaul_data(&status->backhaul);
    wc_free_fem_data(&status->fem);
}

static int get_gps_data(GPSClientData *gps) {

    int ret = STATUS_NOK;
    int  port = 0;
    const char *value = NULL;
    JsonObj *json = NULL;
    JsonObj *lock = NULL;
    JsonObj *coordinates = NULL;
    JsonObj *gpsTime = NULL;

    if (gps == NULL) {
        return STATUS_NOK;
    }

    memset(gps, 0, sizeof(GPSClientData));
    port           = usys_find_service_port(SERVICE_GPS);
    if (port <= 0) {
        usys_log_error("Failed to resolve gps service port");
        return STATUS_NOK;
    }

    if (wc_get_json_from_service(port, "/v1/status", &json) != STATUS_OK) {
        return STATUS_NOK;
    }

    lock = json_object_get(json, "lock");
    coordinates = json_object_get(json, "coordinates");
    gpsTime = json_object_get(json, "time");

    if (!json_is_boolean(lock) ||
        !(json_is_string(coordinates) || json_is_null(coordinates)) ||
        !(json_is_string(gpsTime) || json_is_null(gpsTime))) {
        usys_log_error("Invalid response from gps /v1/status");
        goto cleanup;
    }

    gps->lock = json_boolean_value(lock) ? USYS_TRUE : USYS_FALSE;

    if (json_is_string(coordinates)) {
        value = json_string_value(coordinates);
        if (value == NULL || value[0] == '\0') {
            goto cleanup;
        }

        gps->coordinates = strdup(value);
        if (gps->coordinates == NULL) {
            goto cleanup;
        }
    }

    if (json_is_string(gpsTime)) {
        value = json_string_value(gpsTime);
        if (value == NULL || value[0] == '\0') {
            goto cleanup;
        }

        gps->time = strdup(value);
        if (gps->time == NULL) {
            goto cleanup;
        }
    }

    if (gps->lock &&
        (gps->coordinates == NULL || gps->coordinates[0] == '\0' ||
         gps->time == NULL || gps->time[0] == '\0')) {
        usys_log_error("Incomplete locked response from gps /v1/status");
        goto cleanup;
    }

    gps->available = USYS_TRUE;
    ret = STATUS_OK;

cleanup:
    json_decref(json);
    if (ret != STATUS_OK) {
        wc_free_gps_data(gps);
    }

    return ret;
}

static void collect_radio_data(RadioStatusData *radio) {

    if (!radio) return;

    memset(radio, 0, sizeof(RadioStatusData));

    radio->state = read_device_state_field("radio");
    if (!radio->state) {
        radio->available = USYS_FALSE;
        return;
    }

    radio->available = USYS_TRUE;
}

static void collect_cellular_data(CellularStatusData *cellular) {

    if (!cellular) return;

    memset(cellular, 0, sizeof(CellularStatusData));

    cellular->service = read_device_state_field("service");
    if (!cellular->service) {
        cellular->available = USYS_TRUE;
        cellular->error = strdup("service_state_unavailable");
        return;
    }

    cellular->available = USYS_TRUE;
}

static void collect_power_data(PowerStatusData *power) {

    int port = 0;
    JsonObj *json = NULL;
    JsonObj *lm75 = NULL;
    JsonObj *lm25066 = NULL;

    if (!power) return;

    memset(power, 0, sizeof(PowerStatusData));
    port = usys_find_service_port(SERVICE_POWER);
    if (port <= 0 ||
        wc_get_json_from_service(port, "/v1/status", &json) != STATUS_OK) {
        power->available = USYS_FALSE;
        return;
    }

    power->available  = USYS_TRUE;
    power->ok         = wc_json_bool(json, "ok", false);
    power->board      = wc_json_dup_string(json, "board");
    power->reason     = wc_json_dup_string(json, "reason");
    power->totalWatts = wc_json_num(json, "totalWatts", 0.0);

    lm75 = json_object_get(json, "lm75");
    if (json_is_object(lm75)) {
        power->temperatureC = wc_json_num(lm75, "boardTempC", 0.0);
    } else {
        lm25066 = json_object_get(json, "lm25066");
        if (json_is_object(lm25066)) {
            power->temperatureC = wc_json_num(lm25066, "hsTempC", 0.0);
        }
    }

    json_decref(json);
}

static void collect_switch_data(SwitchStatusData *sw) {

    int port = 0;

    if (!sw) return;

    memset(sw, 0, sizeof(SwitchStatusData));
    sw->available = USYS_TRUE;

    port = usys_find_service_port(SERVICE_SWITCH);
    if (port <= 0) {
        return;
    }

    wc_get_json_from_service(port, "/v1/status", &sw->status);
    wc_get_json_from_service(port, "/v1/ports/policy", &sw->policy);
    wc_get_json_from_service(port, "/v1/ports", &sw->ports);
}

static void collect_controller_data(ControllerStatusData *controller) {

    int port = 0;

    if (!controller) return;

    memset(controller, 0, sizeof(ControllerStatusData));
    controller->available = USYS_TRUE;
    port = usys_find_service_port(SERVICE_CONTROLLER);
    if (port <= 0) {
        return;
    }

    wc_get_json_from_service(port, "/v1/status", &controller->status);
}

static void collect_backhaul_data(BackhaulStatusData *backhaul) {

    int port = 0;

    if (!backhaul) return;

    memset(backhaul, 0, sizeof(BackhaulStatusData));
    backhaul->available = USYS_TRUE;

    port = usys_find_service_port(SERVICE_BACKHAUL);
    if (port <= 0) {
        return;
    }

    wc_get_json_from_service(port, "/v1/status", &backhaul->status);
}

static void collect_fem_data(FemStatusData *fem) {

    int port = 0;

    if (!fem) return;

    memset(fem, 0, sizeof(FemStatusData));
    fem->available = USYS_TRUE;

    port = usys_find_service_port(SERVICE_FEM);
    if (port <= 0) {
        return;
    }

    wc_get_json_from_service(port, "/v1/fems", &fem->status);
}

static bool same_text(JsonObj *sent, JsonObj *reply, const char *key) {

    JsonObj *value = json_object_get(sent, key);

    return json_string_length(value) > 0 &&
           json_equal(value, json_object_get(reply, key));
}

/* Only Starter can retire a result. A generic HTTP success is insufficient. */
static void forward_receipts(Config *config, JsonObj *report, char *body) {

    JsonObj *update = json_object_get(report, "update");
    JsonObj *repair = json_object_get(report, "repair");
    JsonObj *id = json_object_get(repair, "repairId");
    JsonObj *reply = NULL;
    JsonObj *ack = NULL;
    JsonObj *out = NULL;
    const char *result = json_string_value(json_object_get(update, "result"));
    char url[MAX_BUFFER] = {0};
    char *message = NULL;
    long status = 0;

    if (!body || (!update && !repair)) {
        return;
    }

    reply = json_loads(body, JSON_REJECT_DUPLICATES, NULL);
    if (!reply) {
        return;
    }
    ack = json_object_get(reply, "ack");
    out = json_object();
    if (!out) {
        goto done;
    }

    if (result && strcmp(result, "pending") &&
        same_text(update, ack, "operationId")) {
        json_object_set(out, "operationId",
                        json_object_get(update, "operationId"));
    }

    if (json_integer_value(id) > 0 &&
        json_equal(id, json_object_get(ack, "repairId")) &&
        same_text(repair, ack, "phase")) {
        if (json_object_set(out, "repairId", id) ||
            json_object_set(out, "phase", json_object_get(ack, "phase"))) {
            goto done;
        }
    }
    if (!json_object_size(out)) {
        goto done;
    }

    message = json_dumps(out, JSON_COMPACT);
    snprintf(url, sizeof(url), "http://%s:%d/%s", DEF_STARTERD_HOST,
             config->starterdPort, DEF_STARTERD_ACK_EP);
    if (!message ||
        wc_send_request_raw(url, "POST", message, &status, NULL) != STATUS_OK ||
        status < 200 || status >= 300) {
        usys_log_error("Failed to acknowledge results to starter.d");
    }

done:
    usys_free(message);
    json_decref(out);
    json_decref(reply);
}

int send_health_report(Config *config) {

    CappList    *cappList = NULL;
    CappList    *ptr      = NULL;
    CappRuntime *runtime  = NULL;
    JsonObj     *json     = NULL;

    LookoutStatusData statusData = {0};

    char url[MAX_BUFFER] = {0};
    char *ukama  = NULL;
    char *buffer = NULL;
    char *report = NULL;

    int ret    = USYS_TRUE;
    int status = STATUS_NOK;
    int len = 0;
    long httpStatus = 0;

    if (config == NULL || config->nodeID == NULL) {
        return USYS_FALSE;
    }

    if (config->appManager == LOOKOUT_APP_MANAGER_SUPERVISORD) {
        status = get_capps_from_supervisord(config, &cappList);
        if (status != STATUS_OK) {
            usys_log_error("Unable to get apps from supervisord");
        }
    } else {
        status = get_capps_from_starterd(config,
                                         &cappList,
                                         &statusData.starter);
        if (status != STATUS_OK) {
            usys_log_error("Unable to get apps from starter.d");
        }
    }

    if (status == STATUS_OK) {
        for (ptr = cappList; ptr; ptr = ptr->next) {
            if (ptr->capp == NULL || ptr->capp->runtime == NULL) {
                continue;
            }

            runtime = ptr->capp->runtime;
            if (runtime->pid <= 0) {
                continue;
            }

            runtime->memory = get_memory_usage(runtime->pid);
            runtime->disk   = get_disk_usage(runtime->pid);
            runtime->cpu    = get_cpu_usage(runtime->pid);
        }
    }

    collect_power_data(&statusData.power);

    if (config->nodeType == LOOKOUT_NODE_TOWER) {
        collect_cellular_data(&statusData.cellular);
        collect_radio_data(&statusData.radio);

        if (get_gps_data(&statusData.gps) != STATUS_OK) {
            usys_log_error("Unable to get status from gps");
        }

        collect_backhaul_data(&statusData.backhaul);
    }

    if (config->nodeType == LOOKOUT_NODE_AMPLIFIER) {
        collect_radio_data(&statusData.radio);
        collect_fem_data(&statusData.fem);
    }

    if (config->nodeType == LOOKOUT_NODE_CONTROL) {
        collect_switch_data(&statusData.sw);
        collect_controller_data(&statusData.controller);
        collect_backhaul_data(&statusData.backhaul);
    }

    if (!json_serialize_health_report(&json,
                                      config,
                                      cappList,
                                      &statusData)) {
        usys_log_error("Error serializing node status report");
        wc_free_status_data(&statusData);
        wc_free_capp_list(cappList);
        return USYS_FALSE;
    }

    usys_find_ukama_service_address(&ukama);
    if (!ukama) {
        ret = USYS_FALSE;
        goto done;
    }

    len = snprintf(url, sizeof(url), "%s/node/v1/health/nodes/%s/performance",
                   ukama, config->nodeID);
    if (len < 0 || (size_t)len >= sizeof(url)) {
        ret = USYS_FALSE;
        goto done;
    }
    report = json_dumps(json, 0);
    if (!report ||
        wc_send_request_raw(url, "POST", report, &httpStatus, &buffer) ||
        httpStatus < 200 || httpStatus >= 300) {
        usys_log_error("failed to send node status report");
        ret = USYS_FALSE;
    } else {
        forward_receipts(config, json, buffer);
    }

done:
    json_decref(json);
    usys_free(report);
    usys_free(buffer);
    usys_free(ukama);
    wc_free_status_data(&statusData);
    wc_free_capp_list(cappList);

    return ret;
}

void add_capp_to_list(CappList **list,
                      const char *space,
                      const char *name,
                      const char *tag,
                      const char *status,
                      int pid) {

    CappList *newEntry = NULL;
    CappList *tail = NULL;

    if (list == NULL ||
        space == NULL ||
        name == NULL ||
        tag == NULL ||
        status == NULL) {
        return;
    }

    newEntry = (CappList *)calloc(1, sizeof(CappList));
    if (newEntry == NULL) {
        return;
    }

    newEntry->capp = (Capp *)calloc(1, sizeof(Capp));
    if (newEntry->capp == NULL) {
        free(newEntry);
        return;
    }

    newEntry->capp->runtime = (CappRuntime *)calloc(1, sizeof(CappRuntime));
    if (newEntry->capp->runtime == NULL) {
        free(newEntry->capp);
        free(newEntry);
        return;
    }

    newEntry->capp->name  = strdup(name);
    newEntry->capp->tag   = strdup(tag);
    newEntry->capp->space = strdup(space);

    newEntry->capp->runtime->status = strdup(status);
    newEntry->capp->runtime->pid    = pid;

    newEntry->capp->runtime->memory = -1;
    newEntry->capp->runtime->disk   = -1;
    newEntry->capp->runtime->cpu    = -1;

    newEntry->next = NULL;

    if (*list == NULL) {
        *list = newEntry;
        return;
    }

    tail = *list;
    while (tail->next != NULL) {
        tail = tail->next;
    }

    tail->next = newEntry;
}
