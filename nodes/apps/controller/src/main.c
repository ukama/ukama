/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <curl/curl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include "controllerd.h"
#include "config.h"
#include "driver.h"
#include "firmware.h"
#include "metrics_store.h"
#include "sample_loop.h"
#include "web_service.h"
#include "web_client.h"

#include "usys_log.h"
#include "usys_getopt.h"
#include "usys_api.h"

#include "version.h"

static UsysOption longOptions[] = {
    { "logs",    required_argument, 0, 'l' },
    { "help",    no_argument,       0, 'h' },
    { "version", no_argument,       0, 'v' },
    { 0, 0, 0, 0 }
};

static void set_log_level(char *slevel) {
    int ilevel = USYS_LOG_TRACE;

    if (!strcmp(slevel, "TRACE"))      ilevel = USYS_LOG_TRACE;
    else if (!strcmp(slevel, "DEBUG")) ilevel = USYS_LOG_DEBUG;
    else if (!strcmp(slevel, "INFO"))  ilevel = USYS_LOG_INFO;

    usys_log_set_level(ilevel);
}

static void usage(void) {
    usys_puts("Usage: controllerd [options]");
    usys_puts("Options:");
    usys_puts("-h, --help                    Help menu");
    usys_puts("-l, --logs <TRACE|DEBUG|INFO> Log level for the process");
    usys_puts("-v, --version                 Software version");
}

int main(int argc, char **argv) {

    int opt = 0;
    int optIdx = 0;
    int signum = 0;
    int result = 1;
    sigset_t signals = {0};
    char *debug = DEF_LOG_LEVEL;

    Config config = {0};
    SampleLoop sampler = {0};
    Firmware firmware = {0};
    MetricsStore store = {0};
    struct _u_instance inst = {0};
    EpCtx ctx = {0};

    const ControllerDriver *driver = NULL;

    usys_log_set_service(SERVICE_NAME);
    usys_log_info("starting %s", SERVICE_NAME);

    /* All workers inherit this mask. Only the main thread handles shutdown. */
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    if (pthread_sigmask(SIG_BLOCK, &signals, NULL) != 0) {
        usys_log_error("Failed to block termination signals");
        return 1;
    }

    while (1) {
        opt = 0; optIdx = 0;
        opt = usys_getopt_long(argc, argv, "vhl:", longOptions, &optIdx);
        if (opt == -1) break;

        switch (opt) {
        case 'h':
            usage();
            config_print_env_help();
            usys_exit(0);
            break;
        case 'v':
            usys_puts(VERSION);
            usys_exit(0);
            break;
        case 'l':
            debug = optarg;
            set_log_level(debug);
            break;
        default:
            usage();
            usys_exit(1);
        }
    }

    if (config_load_from_env(&config) != 0) {
        usys_log_error("Failed to load config");
        usys_exit(1);
    }
    config_log(&config);

    driver = driver_find(config.driverName);
    if (!driver) {
        usys_log_error("Unknown driver: %s", config.driverName);
        driver_list_available();
        config_free(&config);
        usys_exit(1);
    }

    if (metrics_store_init(&store) != 0) {
        config_free(&config);
        return 1;
    }

    ctx.config = &config;
    ctx.store = &store;
    ctx.firmware = &firmware;

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        usys_log_error("Failed to initialize HTTP client");
        metrics_store_free(&store);
        config_free(&config);
        return 1;
    }

    notifications_start(&config);
    if (firmware_start(&firmware, &sampler, &config, driver, &store) != 0) {
        usys_log_error("Failed to start controller workers");
        goto cleanup;
    }

    if (web_service_start(&config, &inst, &ctx) == 0) {
        result = sigwait(&signals, &signum);
        usys_log_info("stopping %s, signal %d", SERVICE_NAME, signum);
        web_service_stop(&inst);
    } else {
        usys_log_error("Failed to start web service");
    }
    firmware_stop(&firmware);

cleanup:
    notifications_stop();
    curl_global_cleanup();
    metrics_store_free(&store);
    config_free(&config);
    return result;
}
