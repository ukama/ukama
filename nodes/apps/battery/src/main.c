/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <curl/curl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "batteryd.h"
#include "can_transport.h"
#include "web_service.h"
#include "usys_getopt.h"
#include "usys_log.h"
#include "version.h"

static UsysOption options[] = {
    {"help", no_argument, NULL, 'h'},
    {"version", no_argument, NULL, 'v'},
    {"logs", required_argument, NULL, 'l'},
    {NULL, 0, NULL, 0}
};

static int parse_options(int argc, char **argv) {

    int option = 0;
    int index = 0;

    while ((option = usys_getopt_long(argc, argv, "hvl:",
                                      options, &index)) != -1) {
        if (option == 'v') {
            puts(VERSION);
            return 0;
        } else if (option == 'h') {
            puts("Usage: battery.d [-v] [-h] [-l TRACE|DEBUG|INFO]");
            puts("Set BATTERY_CAN_IFACE and BATTERY_PORT for a local bench.");
            return 0;
        } else if (option != 'l') {
            return -1;
        } else if (!strcmp(optarg, "INFO")) {
            usys_log_set_level(USYS_LOG_INFO);
        } else if (!strcmp(optarg, "DEBUG")) {
            usys_log_set_level(USYS_LOG_DEBUG);
        } else if (!strcmp(optarg, "TRACE")) {
            usys_log_set_level(USYS_LOG_TRACE);
        } else {
            return -1;
        }
    }

    return optind == argc ? 1 : -1;
}

int main(int argc, char **argv) {

    Config config = {0};
    MetricsStore store = {0};
    Notifications client = {0};
    CanTransport transport = {0};
    WebService service = {
        .config = &config,
        .store = &store,
        .notifications = &client
    };
    sigset_t signals = {0};
    int signum = 0;
    int result = 1;
    int action = 0;

    usys_log_set_service(SERVICE_NAME);
    action = parse_options(argc, argv);
    if (action <= 0) {
        return action == 0 ? 0 : 1;
    }
    if (config_load(&config)) {
        usys_log_error("Invalid battery configuration or missing battery port");
        return 1;
    }

    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    if (pthread_sigmask(SIG_BLOCK, &signals, NULL) ||
        curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        return 1;
    }
    if (notifications_start(&client, &config)) {
        usys_log_warn("Cannot start notification worker, "
                      "continuing local monitoring");
    }
    if (metrics_store_init(&store, config.maxAgeMs,
                           notifications_queue, &client)) {
        goto cleanup;
    }
    if (can_transport_start(&transport, config.interface, &store)) {
        usys_log_error("Cannot start CAN worker");
        goto free_store;
    }
    if (web_service_start(&service)) {
        usys_log_error("Cannot start battery HTTP service on port %d",
                       config.listenPort);
    } else {
        usys_log_info("Monitoring %s, port %d, profile %s",
                      config.interface, config.listenPort, BATTERY_PROFILE);
        result = sigwait(&signals, &signum);
        web_service_stop(&service);
    }
    can_transport_stop(&transport);

free_store:
    metrics_store_free(&store);
cleanup:
    notifications_stop(&client);
    curl_global_cleanup();
    return result;
}
