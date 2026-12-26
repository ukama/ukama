/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "watchdog.h"
#include "settings.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/watchdog.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define MIN_TIMEOUT 5U
#define NS_PER_SEC  1000000000ULL

static bool nowayout(dev_t device) {

    char path[sizeof(HEALTH_SYS_DIR) + 48] = {0};
    char value[4] = {0};
    ssize_t count = 0;
    int length = 0;
    int fd = -1;

    length = snprintf(path, sizeof(path), "%s/dev/char/%u:%u/nowayout",
                      HEALTH_SYS_DIR, major(device), minor(device));
    if (length < 0 || (size_t)length >= sizeof(path)) {
        return false;
    }

    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    count = read(fd, value, sizeof(value));
    close(fd);

    return count == 2 && value[0] == '1' && value[1] == '\n';
}

static int acquire(const char *device, int inherited) {

    int flags = 0;
    int fd = -1;
    int copy = -1;

    if (!device && inherited >= 3) {
        flags = fcntl(inherited, F_GETFL);
        if (flags < 0) {
            return -1;
        }
        if ((flags & O_ACCMODE) == O_RDONLY) {
            errno = EBADF;
            return -1;
        }
        if (fcntl(inherited, F_SETFD, FD_CLOEXEC)) {
            return -1;
        }
        return inherited;
    }

    if (!device || *device != '/' || inherited != -1) {
        errno = EINVAL;
        return -1;
    }

    flags = O_WRONLY | O_CLOEXEC | O_NOCTTY | O_NOFOLLOW | O_NONBLOCK;
    fd = open(device, flags);
    if (fd < 0 || fd >= 3) {
        return fd;
    }

    /* Keep logs and service redirects away from the watchdog. */
    copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    close(fd);
    return copy;
}

static int configure(Watchdog *wd, unsigned timeout) {

    struct watchdog_info info = {0};
    struct stat st = {0};
    int seconds = 0;
    int status = 0;

    if (fstat(wd->fd, &st)) {
        return -1;
    }
    if (!S_ISCHR(st.st_mode)) {
        errno = ENODEV;
        return -1;
    }
    if (ioctl(wd->fd, WDIOC_GETSUPPORT, &info)) {
        return -1;
    }

    /* A process crash must leave a reset timer running. */
    if ((info.options & WDIOF_ALARMONLY) ||
        (!(info.options & WDIOF_MAGICCLOSE) && !nowayout(st.st_rdev))) {
        errno = ENOTSUP;
        return -1;
    }

    if (!ioctl(wd->fd, WDIOC_GETBOOTSTATUS, &status)) {
        wd->bootStatus = status;
    }

    if (ioctl(wd->fd, WDIOC_GETTIMEOUT, &seconds)) {
        return -1;
    }
    if (timeout && seconds != (int)timeout) {
        seconds = (int)timeout;
        if (ioctl(wd->fd, WDIOC_SETTIMEOUT, &seconds)) {
            return -1;
        }
        if (ioctl(wd->fd, WDIOC_GETTIMEOUT, &seconds)) {
            return -1;
        }
    }

    if (seconds < (int)MIN_TIMEOUT || (timeout && seconds != (int)timeout)) {
        errno = ERANGE;
        return -1;
    }

    wd->timeout = (unsigned)seconds;
    return 0;
}

int watchdog_start(Watchdog *wd, const char *device, int inherited,
                   unsigned timeout) {

    if (!wd || wd->owner || timeout > INT_MAX ||
        (timeout && timeout < MIN_TIMEOUT)) {
        errno = EINVAL;
        return -1;
    }

    wd->bootStatus = -1;
    wd->fd = acquire(device, inherited);
    if (wd->fd < 0) {
        return -1;
    }
    wd->owner = getpid();
    if (configure(wd, timeout)) {
        return -1;
    }

    wd->active = true;
    return watchdog_feed(wd);
}

int watchdog_feed(Watchdog *wd) {

    struct timespec ts = {0};
    uint64_t now = 0;
    uint64_t limit = 0;
    int value = 0;

    if (!wd || wd->owner != getpid()) {
        errno = EPERM;
        return -1;
    }
    if (!wd->active) {
        errno = EPIPE;
        return -1;
    }

    wd->active = false;
    if (clock_gettime(CLOCK_BOOTTIME, &ts)) {
        return -1;
    }

    now = (uint64_t)ts.tv_sec * NS_PER_SEC + ts.tv_nsec;
    limit = wd->timeout * NS_PER_SEC / 2;
    if (wd->lastFeed && now - wd->lastFeed >= limit) {
        errno = ETIMEDOUT;
        return -1;
    }
    if (ioctl(wd->fd, WDIOC_KEEPALIVE, &value)) {
        return -1;
    }

    wd->lastFeed = now;
    wd->active = true;
    return 0;
}
