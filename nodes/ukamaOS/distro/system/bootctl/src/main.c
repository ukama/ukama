/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "boot_internal.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *file) {

    fputs("Usage: bootctl status\n"
          "       bootctl confirm\n"
          "       bootctl recovery REASON\n"
          "       bootctl trial RELEASE REPAIR_ID\n"
          "       bootctl init RELEASE         (factory only)\n"
          "\n"
          "Early boot: select or fallback on CNode, adopt on COM/ANode.\n"
          "Release and reason are tokens. Repair IDs increase from 1.\n"
          "No command reboots the system.\n", file);
}

static int status(void) {

    BootState state = {0};

    if (bootctl_status(&state)) {
        return -1;
    }

    printf("board=%s\n", state.board);
    printf("current=%c\n", state.current);
    printf("next=%c\n", state.next);
    printf("mode=%s\n", boot_mode(state.mode));
    printf("tries=%u\n", state.tries);
    printf("generation=%" PRIu64 "\n", state.generation);
    printf("boot_id=%s\n", state.bootId);
    printf("release=%s\n", state.release);
    printf("repair=%" PRIu64 "\n", state.repair);
    printf("reason=%s\n", state.reason);

    return fflush(stdout);
}

static int trial(const char *release, const char *value) {

    char *end = NULL;
    uint64_t id = 0;

    if (*value < '1' || *value > '9') {
        errno = EINVAL;
        return -1;
    }

    errno = 0;
    id = strtoull(value, &end, 10);
    if (errno || *end) {
        errno = EINVAL;
        return -1;
    }

    return bootctl_trial(release, id);
}

static int command(int argc, char **argv) {

    const char *cmd = argv[1];
    char root = 'B';
    int rc = -1;

    if (argc == 2 && !strcmp(cmd, "status")) {
        return status();
    }
    if (argc == 2 && !strcmp(cmd, "confirm")) {
        return bootctl_confirm();
    }
    if (argc == 3 && !strcmp(cmd, "recovery")) {
        return bootctl_recovery(argv[2]);
    }
    if (argc == 4 && !strcmp(cmd, "trial")) {
        return trial(argv[2], argv[3]);
    }
    if (argc == 3 && !strcmp(cmd, "init")) {
        return bootctl_init(argv[2]);
    }
    if (argc == 2 && !strcmp(cmd, "adopt")) {
        return boot_adopt();
    }
    if (argc == 2 && !strcmp(cmd, "fallback")) {
        return boot_fallback();
    }
    if (argc == 2 && !strcmp(cmd, "select")) {
        rc = boot_select(&root);
        printf("%c\n", root);
        return rc;
    }

    usage(stderr);
    return 2;
}

int main(int argc, char **argv) {

    int rc = 0;

    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        usage(stdout);
        return 0;
    }

    rc = command(argc, argv);
    if (rc < 0) {
        fprintf(stderr, "bootctl: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }

    return rc;
}
