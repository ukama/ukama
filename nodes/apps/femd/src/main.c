/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

#include "usys_log.h"
#include "usys_getopt.h"
#include "usys_api.h"

#include "version.h"

static App gApp;

static void on_signal(int sig) {
    (void)sig;
    app_request_stop(&gApp);
}

static UsysOption longOptions[] = {
    { "config",  required_argument, 0, 'c' },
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

    usys_puts("Usage: fem.d [options]");
    usys_puts("Options:");
    usys_puts("-h, --help                    Help menu");
    usys_puts("-c, --config                  Safety config (json)");
    usys_puts("-l, --logs <TRACE|DEBUG|INFO> Log level for the process");
    usys_puts("-v, --version                 Software version");
}

static int read_fem_band(const char *path, char *band, size_t size) {

    struct stat st = { 0 };
    ssize_t len = 0;
    int fd = -1;

    fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return STATUS_NOK;
    }

    if (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        st.st_size < 3 || st.st_size > (off_t)size) {
        close(fd);
        return STATUS_NOK;
    }

    len = read(fd, band, size);
    close(fd);

    /* The flasher writes one band followed by a newline. */
    if (len < 3 || len != st.st_size || band[len - 1] != '\n' ||
        memchr(band, '\0', len)) {
        return STATUS_NOK;
    }

    band[len - 1] = '\0';
    return STATUS_OK;
}

static int load_fem_band(void) {

    const char *path = getenv(ENV_FEM_BAND_FILE);
    const char *env = getenv(ENV_FEM_BAND);
    const char *end = NULL;
    char band[4] = { 0 };
    size_t len = 0;

    if (path) {
        if (read_fem_band(path, band, sizeof(band)) != STATUS_OK) {
            usys_log_error("Cannot read factory FEM band from %s", path);
            return STATUS_NOK;
        }
    } else if (env) {
        /* Older manifests pass the band directly. */
        env += strspn(env, " \t\r\n");
        len = strcspn(env, " \t\r\n");
        end = env + len;
        end += strspn(end, " \t\r\n");
        if (len >= sizeof(band) || *end) {
            usys_log_error("Invalid %s", ENV_FEM_BAND);
            return STATUS_NOK;
        }

        memcpy(band, env, len);
        if (band[0] == 'b') {
            band[0] = 'B';
        }
    }

    if (strcmp(band, "B1") && strcmp(band, "B41") && strcmp(band, "B48")) {
        usys_log_error("Missing or invalid FEM band, expected B1, B41 or B48");
        return STATUS_NOK;
    }

    if (setenv(ENV_FEM_BAND, band, 1)) {
        usys_log_error("Cannot set %s", ENV_FEM_BAND);
        return STATUS_NOK;
    }

    return STATUS_OK;
}

int main(int argc, char **argv) {

    int opt = 0;
    int optIdx = 0;
    const char *cfgPath = NULL;

    usys_log_set_service(SERVICE_NAME);

    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);

    while (1) {
        optIdx = 0;
        opt = usys_getopt_long(argc, argv, "vhl:c:", longOptions, &optIdx);
        if (opt == -1) {
            break;
        }

        switch (opt) {
        case 'h':
            usage();
            usys_exit(0);
            break;
        case 'v':
            usys_puts(VERSION);
            usys_exit(0);
            break;
        case 'l':
            set_log_level(optarg);
            break;
        case 'c':
            cfgPath = optarg;
            break;
        default:
            usage();
            usys_exit(0);
        }
    }

    if (cfgPath == NULL) {
        usys_log_error("Missing arg");
        usage();
        return 1;
    }

    if (load_fem_band() != STATUS_OK) {
        return 1;
    }

    if (app_init(&gApp, cfgPath) != STATUS_OK) {
        usys_log_error("app init failed");
        app_cleanup(&gApp);
        return 1;
    }

    (void)app_run(&gApp);
    app_cleanup(&gApp);

    return 0;
}
