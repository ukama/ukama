/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "controllerd.h"
#include "driver.h"
#include "usys_api.h"
#include "usys_log.h"
#include "usys_file.h"
#include "usys_services.h"

static char *getenv_dup(const char *name, const char *def) {
    const char *val = getenv(name);
    if (val && *val) {
        return strdup(val);
    }
    return def ? strdup(def) : NULL;
}

static int getenv_int(const char *name, int def) {
    const char *val = getenv(name);
    char *end = NULL;
    long number = 0;

    if (!val || !*val) {
        return def;
    }

    errno = 0;
    number = strtol(val, &end, 10);
    if (errno || *end || number < 1 || number > INT_MAX) {
        return -1;
    }

    return (int)number;
}

static double getenv_double(const char *name, double def) {
    const char *val = getenv(name);
    if (val && *val) {
        return atof(val);
    }
    return def;
}

static bool getenv_bool(const char *name, bool def) {
    const char *val = getenv(name);
    if (val && *val) {
        if (strcasecmp(val, "true") == 0 || strcmp(val, "1") == 0) {
            return true;
        }
        if (strcasecmp(val, "false") == 0 || strcmp(val, "0") == 0) {
            return false;
        }
    }
    return def;
}

int config_load_from_env(Config *config) {

    int port = 0;
    int sampleMs = 0;
    const char *serial = getenv("CONTROLLER_EXPECTED_SERIAL");

    if (!config) {
        return -1;
    }

    memset(config, 0, sizeof(*config));
    port = usys_find_service_port(SERVICE_CONTROLLER);
    if (port < 1 || port > UINT16_MAX) {
        usys_log_error("config: controller.d service port unavailable");
        return -1;
    }

    config->listenPort = (uint16_t)port;
    config->notifyPort = usys_find_service_port(SERVICE_NOTIFY);
    config->nodedPort = usys_find_service_port(SERVICE_NODE);

    sampleMs = getenv_int("CONTROLLER_SAMPLE_MS", DEF_SAMPLE_MS);
    if (sampleMs < 1) {
        usys_log_error("config: invalid CONTROLLER_SAMPLE_MS");
        return -1;
    }

    config->listenAddr = getenv_dup("CONTROLLER_LISTEN_ADDR", DEF_LISTEN_ADDR);
    config->sampleMs   = (uint32_t)sampleMs;
    config->driverName = getenv_dup("CONTROLLER_DRIVER", "victron");
    config->serialPort = getenv_dup("CONTROLLER_SERIAL_PORT", DEF_SERIAL_PORT);
    config->expectedSerial = getenv_dup("CONTROLLER_EXPECTED_SERIAL", NULL);
    config->baudRate   = getenv_int("CONTROLLER_BAUD_RATE", DEF_BAUD_RATE);

    snprintf(config->notifyHost, sizeof(config->notifyHost), "%s",
             getenv("NOTIFY_HOST") ? getenv("NOTIFY_HOST") : DEF_NOTIFY_HOST);
    snprintf(config->notifyPath, sizeof(config->notifyPath), "%s", DEF_NOTIFY_EP);
    snprintf(config->nodedHost, sizeof(config->nodedHost), "%s",
             getenv("NODED_HOST") ? getenv("NODED_HOST") : DEF_NODED_HOST);

    config->enableNotify   = getenv_bool("CONTROLLER_ENABLE_NOTIFY", true);
    config->lowVoltageWarn = getenv_double("CONTROLLER_LOW_VOLT_WARN",
                                           DEF_LOW_VOLT_WARN);
    config->lowVoltageCrit = getenv_double("CONTROLLER_LOW_VOLT_CRIT",
                                           DEF_LOW_VOLT_CRIT);
    config->highTempWarn   = getenv_double("CONTROLLER_HIGH_TEMP_WARN",
                                           DEF_HIGH_TEMP_WARN);
    config->highTempCrit   = getenv_double("CONTROLLER_HIGH_TEMP_CRIT",
                                           DEF_HIGH_TEMP_CRIT);
    config->nodeId = getenv_dup("NODE_ID", "unknown");

    if (!config->serialPort || config->serialPort[0] != '/') {
        usys_log_error("config: CONTROLLER_SERIAL_PORT needs an absolute path");
        config_free(config);
        return -1;
    }

    if (serial && *serial && (!config->expectedSerial ||
        strlen(serial) >= CONTROLLER_SERIAL_SIZE || strpbrk(serial, " \t\r\n"))) {
        usys_log_error("config: invalid CONTROLLER_EXPECTED_SERIAL");
        config_free(config);
        return -1;
    }

    if (!config->listenAddr || !config->nodeId || !config->driverName) {
        usys_log_error("config: missing controller settings");
        config_free(config);
        return -1;
    }

    if (config->baudRate != 19200 && config->baudRate != 9600 &&
        config->baudRate != 115200) {
        usys_log_error("config: unsupported CONTROLLER_BAUD_RATE");
        config_free(config);
        return -1;
    }

    return 0;
}

void config_log(const Config *config) {
    if (!config) return;

    usys_log_info("Configuration:");
    usys_log_info("  Web service: %s:%d", config->listenAddr, config->listenPort);
    usys_log_info("  Sample interval: %d ms", config->sampleMs);
    usys_log_info("  Driver: %s", config->driverName);
    usys_log_info("  Serial port: %s @ %d baud", config->serialPort, config->baudRate);
    usys_log_info("  Notify.d: %s:%d%s (enabled=%s)",
                  config->notifyHost, config->notifyPort, config->notifyPath,
                  config->enableNotify ? "yes" : "no");
    usys_log_info("  Alarm thresholds:");
    usys_log_info("    Low voltage: warn=%.2fV crit=%.2fV",
                  config->lowVoltageWarn, config->lowVoltageCrit);
    usys_log_info("    High temp: warn=%.1f°C crit=%.1f°C",
                  config->highTempWarn, config->highTempCrit);
    usys_log_info("  Node ID: %s", config->nodeId);
}

void config_print_env_help(void) {
    usys_puts("\nEnvironment variables:");
    usys_puts("  CONTROLLER_LISTEN_ADDR    Listen address (default: 0.0.0.0)");
    usys_puts("  HTTP port                 Discovered from the controller.d service");
    usys_puts("  CONTROLLER_SAMPLE_MS      Sample interval in ms (default: 1000)");
    usys_puts("  CONTROLLER_DRIVER         Driver name: victron (default: victron)");
    usys_puts("  CONTROLLER_SERIAL_PORT    Fixed UART or stable path (default: " DEF_SERIAL_PORT ")");
    usys_puts("  CONTROLLER_EXPECTED_SERIAL Optional charger SER# to check at startup");
    usys_puts("  CONTROLLER_BAUD_RATE      Serial baud rate (default: 19200)");
    usys_puts("  CONTROLLER_ENABLE_NOTIFY  Enable notify.d integration (default: true)");
    usys_puts("  CONTROLLER_LOW_VOLT_WARN  Low voltage warning threshold (default: 46.0V, 48V system)");
    usys_puts("  CONTROLLER_LOW_VOLT_CRIT  Low voltage critical threshold (default: 44.0V, 48V system)");
    usys_puts("  CONTROLLER_HIGH_TEMP_WARN High temperature warning threshold (default: 55°C)");
    usys_puts("  CONTROLLER_HIGH_TEMP_CRIT High temperature critical threshold (default: 65°C)");
    usys_puts("  NOTIFY_HOST               Notify.d host (default: " DEF_NOTIFY_HOST ")");
    usys_puts("  NODE_ID                   Node identifier");
}

void config_free(Config *config) {
    if (!config) return;

    if (config->listenAddr) {
        free(config->listenAddr);
        config->listenAddr = NULL;
    }
    if (config->driverName) {
        free(config->driverName);
        config->driverName = NULL;
    }
    if (config->serialPort) {
        free(config->serialPort);
        config->serialPort = NULL;
    }
    free(config->expectedSerial);
    config->expectedSerial = NULL;
    if (config->nodeId) {
        free(config->nodeId);
        config->nodeId = NULL;
    }
}
