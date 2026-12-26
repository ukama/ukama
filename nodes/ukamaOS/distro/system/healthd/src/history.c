/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "healthd.h"

#define BOOT_DIR HEALTH_DATA_DIR "/boot"
#define HISTORY  "healthd"
#define TEMP     "healthd.new"

/* Keep the reset budget independent of Starter's update journal. */
static int open_history(void) {

    struct stat parent = {0};
    struct stat data = {0};
    struct stat dir = {0};

    if (stat(HEALTH_DATA_DIR "/..", &parent) ||
        lstat(HEALTH_DATA_DIR, &data)) {
        return -1;
    }

    if (!S_ISDIR(data.st_mode) || data.st_dev == parent.st_dev) {
        errno = EPERM;
        return -1;
    }
    if (mkdir(BOOT_DIR, 0700) && errno != EEXIST) {
        return -1;
    }
    if (lstat(BOOT_DIR, &dir) || !S_ISDIR(dir.st_mode) ||
        data.st_dev != dir.st_dev ||
        dir.st_uid != geteuid() || (dir.st_mode & 0022)) {
        errno = EPERM;
        return -1;
    }

    return open(BOOT_DIR, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
}

int history_save(const Platform *platform) {

    int dir = open_history();
    int fd = -1;
    int rc = -1;
    int flags = O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC;
    char line[128] = {0};
    int n = 0;

    if (dir < 0) {
        return -1;
    }

    n = snprintf(line, sizeof(line), "%s %u %u\n", platform->boot.bootId,
                 platform->resets, platform->restarts);
    if (n <= 0 || (size_t)n >= sizeof(line)) {
        goto end;
    }

    if (unlinkat(dir, TEMP, 0) && errno != ENOENT) {
        goto end;
    }
    fd = openat(dir, TEMP, flags, 0600);
    if (fd < 0 || write(fd, line, n) != n || fsync(fd)) {
        goto end;
    }
    rc = close(fd);
    fd = -1;
    if (rc || renameat(dir, TEMP, dir, HISTORY)) {
        rc = -1;
        goto end;
    }
    rc = fsync(dir);

end:
    if (fd >= 0) {
        close(fd);
    }
    close(dir);
    return rc;
}

int history_load(Platform *platform, int bootStatus) {

    int dir = open_history();
    int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = -1;
    char id[65] = {0};
    char line[128] = {0};
    char canonical[128] = {0};
    int size = 0;
    struct stat st = {0};
    ssize_t n = 0;
    unsigned resets = 0;
    unsigned restarts = 0;
    bool missing = false;

    if (dir < 0) {
        return -1;
    }
    fd = openat(dir, HISTORY, flags);
    missing = fd < 0 && errno == ENOENT;
    close(dir);
    if (fd < 0 && !missing) {
        return -1;
    }

    if (fd >= 0) {
        if (!fstat(fd, &st) && S_ISREG(st.st_mode) &&
            st.st_uid == geteuid() && !(st.st_mode & 0077)) {
            n = read(fd, line, sizeof(line) - 1);
        }
        close(fd);
        if (n < 1 || n != st.st_size || line[n - 1] != '\n' ||
            sscanf(line, "%64[0-9a-f-] %9u %9u", id, &resets,
                   &restarts) != 3 || strlen(id) != 36) {
            return -1;
        }
        size = snprintf(canonical, sizeof(canonical), "%s %u %u\n",
                        id, resets, restarts);
        if (size != n || memcmp(line, canonical, n) ||
            resets > HEALTH_MAX_RESETS || restarts > HEALTH_MAX_RESTARTS) {
            return -1;
        }
    }

    if (!strcmp(id, platform->boot.bootId)) {
        platform->resets = resets;
        platform->restarts = restarts;
        return 0;
    }

    /* DEV01 already bounds unconfirmed boots. Count watchdog resets
     * after confirmation separately and only once per new boot.
     */
    if (platform->boot.mode == BOOT_TRIAL) {
        resets = 0;
    } else if (platform->boot.mode == BOOT_NORMAL &&
               platform->boot.tries == BOOT_ATTEMPTS - 1 &&
               resets < HEALTH_MAX_RESETS && bootStatus >= 0 &&
               (bootStatus & WDIOF_CARDRESET)) {
        resets++;
    }

    platform->resets = resets;
    platform->restarts = 0;
    return history_save(platform);
}
