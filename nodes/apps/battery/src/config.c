/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "batteryd.h"
#include "config.h"
#include "usys_file.h"
#include "usys_services.h"

static int number(const char *text, int min, int max) {

    long value = 0;

    if (!text || !*text || strspn(text, "0123456789") != strlen(text)) {
        return -1;
    }
    value = strtol(text, NULL, 10);
    if (value < min || value > max) {
        return -1;
    }
    return (int)value;
}

static int instance_id(Config *config) {

    unsigned char bytes[16] = {0};
    FILE *file = fopen("/proc/sys/kernel/random/boot_id", "r");
    size_t i = 0;

    if (file) {
        if (!fgets(config->bootId, sizeof(config->bootId), file) ||
            strlen(config->bootId) != 36) {
            config->bootId[0] = '\0';
        }
        fclose(file);
    }
    if (getrandom(bytes, sizeof(bytes), 0) != sizeof(bytes)) {
        return -1;
    }
    for (i = 0; i < sizeof(bytes); i++) {
        snprintf(config->instanceId + 2 * i, 3, "%02x", bytes[i]);
    }
    return 0;
}

int config_load(Config *config) {

    const char *name = getenv("BATTERY_CAN_IFACE");
    const char *profile = getenv("BATTERY_PROFILE");
    const char *address = getenv("BATTERY_LISTEN_ADDR");
    const char *port = getenv("BATTERY_PORT");
    const char *age = getenv("BATTERY_MAX_AGE_MS");
    const char *notify = getenv("BATTERY_ENABLE_NOTIFY");
    const char *node = getenv("NODE_ID");
    int timeout = age ? number(age, 200, 60000) : MAX_AGE_MS;

    if (!name) {
        name = "can0";
    }
    if (!address) {
        address = "127.0.0.1";
    }
    if (!*name || strlen(name) >= sizeof(config->interface) ||
        strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                     "0123456789_.-") != strlen(name) ||
        (profile && strcmp(profile, BATTERY_PROFILE)) || timeout < 0) {
        return -1;
    }
#if BATTERY_TEST != 1
    if (!strcmp(name, "stdin")) {
        return -1;
    }
#endif

    memset(config, 0, sizeof(*config));
    config->nodeId = node && *node ? node : "unknown";
    config->maxAgeMs = (uint32_t)timeout;
    snprintf(config->interface, sizeof(config->interface), "%s", name);

    /* Use the platform key when provisioned. The bench can select a port
     * without changing the system registry or inventing a production port. */
    config->listenPort = port ? number(port, 1, UINT16_MAX) :
                         usys_find_service_port("battery");
    if (config->listenPort <= 0 || config->listenPort > UINT16_MAX ||
        inet_pton(AF_INET, address, &config->address.sin_addr) != 1) {
        return -1;
    }
    config->address.sin_family = AF_INET;
    config->address.sin_port = htons(config->listenPort);

    if (!notify || !strcmp(notify, "true")) {
        config->notifyPort = usys_find_service_port(SERVICE_NOTIFY);
    } else if (strcmp(notify, "false")) {
        return -1;
    }
    return instance_id(config);
}
