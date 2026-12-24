/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "config.h"
#include "starterd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "usys_log.h"
#include "usys_file.h"
#include "usys_services.h"

static int cfg_get_int(const char *name, int defVal) {

    const char *v = NULL;
    char *end = NULL;
    long n = 0;

    v = getenv(name);
    if (!v || !*v) return defVal;

    end = NULL;
    n = strtol(v, &end, 10);
    if (end == v || *end != '\0') return defVal;

    if (n < -2147483648L) n = -2147483648L;
    if (n >  2147483647L) n =  2147483647L;

    return (int)n;
}

static char* cfg_get_str(const char *name, const char *defVal) {

    const char *v = NULL;

    v = getenv(name);
    if (v && *v) {
        return strdup(v);
    }

    if (defVal) {
        return strdup(defVal);
    }

    return NULL;
}

static int cfg_service_port(const char *envName,
                            const char *serviceName,
                            int fallback) {

    int port = 0;

    port = cfg_get_int(envName, 0);
    if (port > 0 && port <= 65535) return port;

    port = usys_find_service_port((char *)serviceName);
    return port > 0 ? port : fallback;
}

static void cfg_trim(char *s) {

    char *p = NULL;
    char *e = NULL;

    if (!s) return;

    p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);

    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) e--;
    *e = '\0';
}

static void cfg_apply_kv(const char *key, const char *val) {

    if (!key || !*key) return;
    if (!val) val = "";

    if (setenv(key, val, 0) != 0) {
        /* ignore */
    }
}

static void cfg_load_env_file_if_enabled(void) {

    const char *path = NULL;
    FILE *f = NULL;
    char line[1024] = {0};
    char *eq = NULL;
    char *key = NULL;
    char *val = NULL;

    path = getenv("STARTERD_CONFIG");
    if (!path || !*path) return;

    f = fopen(path, "r");
    if (!f) {
        usys_log_error("config: unable to open STARTERD_CONFIG=%s", path);
        return;
    }

    while (fgets(line, sizeof(line), f) != NULL) {

        cfg_trim(line);
        if (line[0] == '\0') continue;
        if (line[0] == '#') continue;

        eq = strchr(line, '=');
        if (!eq) continue;

        *eq = '\0';
        key = line;
        val = eq + 1;

        cfg_trim(key);
        cfg_trim(val);

        cfg_apply_kv(key, val);
    }

    fclose(f);
}

static bool cfg_validate(Config *config) {

    if (!config->manifestPath || !*config->manifestPath) {
        usys_log_error("config: manifest path missing");
        return false;
    }

    if (config->httpPort <= 0 || config->httpPort > 65535) {
        usys_log_error("config: invalid http port %d", config->httpPort);
        return false;
    }

    if (config->wimcPort <= 0 || config->wimcPort > 65535) {
        usys_log_error("config: invalid wimc port %d", config->wimcPort);
        return false;
    }

    if (!config->lifecycleHost || !*config->lifecycleHost) {
        usys_log_error("config: lifecycle host missing");
        return false;
    }

    if (config->lifecyclePort <= 0 || config->lifecyclePort > 65535) {
        usys_log_error("config: invalid lifecycle port %d",
                       config->lifecyclePort);
        return false;
    }

    if (config->commitTimeoutSec <= 0)      config->commitTimeoutSec = 20;
    if (config->pingTimeoutSec <= 0)        config->pingTimeoutSec = 3;
    if (config->readyTimeoutSec <= 0) {
        config->readyTimeoutSec = STARTERD_DEFAULT_READY_TIMEOUT_SEC;
    }
    if (config->readyPollSec <= 0) {
        config->readyPollSec = STARTERD_DEFAULT_READY_POLL_SEC;
    }
    if (config->termGraceSec <= 0)          config->termGraceSec = 5;
    if (config->restartMaxBackoffSec <= 0)  config->restartMaxBackoffSec = 60;
    if (config->restartStableResetSec <= 0) config->restartStableResetSec = 300;
    if (!config->logSpoolDir || !*config->logSpoolDir) {
        usys_log_error("config: log spool directory missing");
        return false;
    }
    if (config->logSpoolMaxBytes <= 0) {
        config->logSpoolMaxBytes =
            STARTERD_DEFAULT_LOG_SPOOL_MAX_BYTES;
    }
    if (config->logRecordMaxBytes <= 0) {
        config->logRecordMaxBytes = STARTERD_DEFAULT_LOG_RECORD_MAX;
    }
    if (config->logReconnectMs <= 0) {
        config->logReconnectMs = STARTERD_DEFAULT_LOG_RECONNECT_MS;
    }
    if (!config->rlogSocketPath || !*config->rlogSocketPath) {
        usys_log_error("config: rlog socket path missing");
        return false;
    }

    return true;
}

bool config_load(Config *config) {

    if (!config) {
        return false;
    }

    memset(config, 0, sizeof(*config));

    cfg_load_env_file_if_enabled();

    config->manifestPath =
        cfg_get_str("STARTERD_MANIFEST",
                    STARTERD_DEFAULT_MANIFEST_FILE);
    config->readyFile = cfg_get_str("STARTERD_READY_FILE",
                                    STARTERD_DEFAULT_READY_FILE);
    config->rlogSocketPath = cfg_get_str("STARTERD_RLOG_SOCKET",
                                         STARTERD_DEFAULT_RLOG_SOCKET);
    config->logSpoolDir = cfg_get_str("STARTERD_LOG_SPOOL_DIR",
                                      STARTERD_DEFAULT_LOG_SPOOL_DIR);
    config->logSpoolMaxBytes =
        cfg_get_int("STARTERD_LOG_SPOOL_MAX_BYTES",
                    STARTERD_DEFAULT_LOG_SPOOL_MAX_BYTES);
    config->logRecordMaxBytes =
        cfg_get_int("STARTERD_LOG_RECORD_MAX_BYTES",
                    STARTERD_DEFAULT_LOG_RECORD_MAX);
    config->logReconnectMs =
        cfg_get_int("STARTERD_LOG_RECONNECT_MS",
                    STARTERD_DEFAULT_LOG_RECONNECT_MS);

    config->appsRoot     = cfg_get_str("STARTERD_APPS_ROOT", "/ukama/apps");
    config->pkgsDir =
        cfg_get_str("STARTERD_PKGS_DIR", "/ukama/apps/pkgs");
    config->stateDir =
        cfg_get_str("STARTERD_STATE_DIR", "/ukama/state/starterd");

    config->httpAddr     = cfg_get_str("STARTERD_HTTP_ADDR", "127.0.0.1");

    config->httpPort = cfg_service_port("STARTERD_HTTP_PORT",
                                        SERVICE_STARTER,
                                        0);
    if (config->httpPort <= 0) {
        usys_log_error("SERVICE_STARTER port not found in service registry");
        return false;
    }

    config->wimcHost = cfg_get_str("STARTERD_WIMC_HOST", "127.0.0.1");
    config->wimcPort = cfg_service_port("STARTERD_WIMC_PORT",
                                        SERVICE_WIMC,
                                        0);
    if (config->wimcPort <= 0) {
        usys_log_error("SERVICE_WIMC port not found in service registry");
        return false;
    }

    config->wimcPathTemplate =
        cfg_get_str("STARTERD_WIMC_PATH_TEMPLATE", "/v1/apps/%s/%s");

    config->lifecycleHost =
        cfg_get_str("STARTERD_LIFECYCLE_HOST", "127.0.0.1");
    config->lifecyclePort =
        cfg_service_port("STARTERD_LIFECYCLE_PORT",
                         SERVICE_LIFECYCLE,
                         STARTERD_DEFAULT_LIFECYCLE_PORT);

    config->commitTimeoutSec = cfg_get_int("STARTERD_COMMIT_TIMEOUT_SEC", 60);
    config->observeSec = cfg_get_int("STARTERD_OBSERVE_SEC", 1800);
    if (config->observeSec < 1 || config->observeSec > 86400) {
        usys_log_error("STARTERD_OBSERVE_SEC must be 1 to 86400");
        return false;
    }
    config->pingTimeoutSec   = cfg_get_int("STARTERD_PING_TIMEOUT_SEC",   3);
    config->readyTimeoutSec =
        cfg_get_int("STARTERD_READY_TIMEOUT_SEC",
                    STARTERD_DEFAULT_READY_TIMEOUT_SEC);
    config->readyPollSec =
        cfg_get_int("STARTERD_READY_POLL_SEC",
                    STARTERD_DEFAULT_READY_POLL_SEC);
    config->termGraceSec     = cfg_get_int("STARTERD_TERM_GRACE_SEC",     5);

    config->restartMaxBackoffSec =
        cfg_get_int("STARTERD_RESTART_MAX_BACKOFF_SEC", 60);
    config->restartStableResetSec =
        cfg_get_int("STARTERD_RESTART_STABLE_RESET_SEC", 300);

    config->bootSpace = cfg_get_str("STARTERD_BOOT_SPACE", "boot");

    return cfg_validate(config);
}

void config_free(Config *config) {

    if (!config) return;

    free(config->manifestPath);
    free(config->readyFile);
    free(config->rlogSocketPath);
    free(config->logSpoolDir);
    free(config->appsRoot);
    free(config->pkgsDir);
    free(config->stateDir);
    free(config->httpAddr);
    free(config->wimcHost);
    free(config->wimcPathTemplate);
    free(config->lifecycleHost);
    free(config->bootSpace);

    memset(config, 0, sizeof(*config));
}
