/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "healthd.h"

static int load_boot(Health *health) {

    Platform *platform = &health->platform;
    BootState *boot    = &platform->boot;

    if (bootctl_status(boot) || boot->current != 'A') {
        return -1;
    }
    if (boot->mode == BOOT_REQUESTED) {
        return 0;
    }
    if (boot->mode != BOOT_NORMAL && boot->mode != BOOT_TRIAL &&
        boot->mode != BOOT_CONFIRMED) {
        return -1;
    }

    return history_load(platform, health->wd.bootStatus);
}

/* A successful write is insufficient. Read back this boot's decision. */
static int update_boot(BootState *boot, Action action, const char *reason) {

    BootState saved = {0};
    int rc = -1;

    if (action == REQUEST_B) {
        rc = bootctl_recovery(reason);
    } else {
        rc = bootctl_confirm();
    }

    if (rc || bootctl_status(&saved) || saved.current != 'A' ||
        strcmp(saved.bootId, boot->bootId)) {
        return -1;
    }
    if (action == REQUEST_B) {
        if (saved.mode != BOOT_REQUESTED || saved.tries || saved.next != 'B') {
            return -1;
        }
    } else if (saved.mode != BOOT_CONFIRMED || saved.next != 'A' ||
               saved.tries != BOOT_ATTEMPTS) {
        return -1;
    }

    *boot = saved;
    return 0;
}

static int restart_service(Health *health) {

    const char *name = health->rescue ? HEALTH_RECOVERY : HEALTH_STARTER;
    const char *unit = health->rescue ? HEALTH_RECOVERY ".service" :
                                       HEALTH_STARTER ".service";

    if (!health->rescue && history_save(&health->platform)) {
        return -1;
    }

    if (!strcmp(HEALTH_INIT, "systemd")) {
        execl(HEALTH_MANAGER, HEALTH_MANAGER, "restart", unit, (char *)NULL);
    } else {
        execl(HEALTH_MANAGER, HEALTH_MANAGER, name, "restart", (char *)NULL);
    }
    return -1;
}

static int perform(Health *health, Action action, const char *reason) {

    Platform *platform = &health->platform;

    switch (action) {
    case LOAD_BOOT:
        return load_boot(health);
    case CONFIRM_A:
    case REQUEST_B:
        return update_boot(&platform->boot, action, reason);
    case CLEAR_HISTORY:
        platform->resets = 0;
        platform->restarts = 0;
        return history_save(platform);
    case RESTART_SERVICE:
        return restart_service(health);
    case REBOOT_BOARD:
        execl(HEALTH_REBOOT, HEALTH_REBOOT, (char *)NULL);
        return -1;
    }

    return -1;
}

/* Storage and service managers can block. Feed only for a bounded wait. */
static int wait_child(Health *health, pid_t pid) {

    uint64_t limit = clock_ms() + HEALTH_STOP_SEC * 1000ULL;
    int status = 0;
    pid_t result = -1;

    while (clock_ms() < limit) {
        result = waitpid(pid, &status, WNOHANG);
        if (result == pid) {
            return WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : -1;
        }
        if (result < 0 && errno != EINTR) {
            return -1;
        }
        if (tick(health)) {
            break;
        }
        usleep(100000);
    }

    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
    usleep(100000);
    if (!waitpid(pid, NULL, WNOHANG)) {
        /* Avoid piling up workers on a wedged storage device. */
        health->wd.active = false;
    }
    return -1;
}

int control(Health *health, Action action, const char *reason) {

    int fds[2] = {-1, -1};
    int rc = -1;
    pid_t pid = -1;
    Platform result = {0};

    if (!health->active || !health->wd.active || stopping() ||
        (health->rescue && action != RESTART_SERVICE)) {
        return -1;
    }

    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK)) {
        return -1;
    }
    pid = fork();
    if (!pid) {
        close(fds[0]);
        close(health->wd.fd);
        if (setpgid(0, 0) || perform(health, action, reason)) {
            _exit(1);
        }
        rc = write(fds[1], &health->platform, sizeof(result));
        _exit(rc == sizeof(result) ? 0 : 1);
    }

    close(fds[1]);
    if (pid > 0) {
        rc = wait_child(health, pid);
    }
    if (!rc && action != RESTART_SERVICE && action != REBOOT_BOARD) {
        if (read(fds[0], &result, sizeof(result)) == sizeof(result)) {
            health->platform = result;
        } else {
            rc = -1;
        }
    }
    close(fds[0]);

    return rc;
}
