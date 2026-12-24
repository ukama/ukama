/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "boot_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const slots[] = {"even", "odd"};
static const char pending[] = "state.pending";

static bool absent(int dir, const char *name) {

    struct stat st = {0};

    return fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) && errno == ENOENT;
}

static bool read_slot(int dir, const char *name, BootState *state) {

    char data[RECORD_SIZE + 1] = {0};
    int flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
    struct stat st = {0};
    int fd = -1;
    ssize_t n = 0;
    bool valid = false;

    fd = openat(dir, name, flags);
    if (fd < 0) {
        return false;
    }

    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
        st.st_uid == geteuid() && (st.st_mode & 07777) == 0600) {
        n = read(fd, data, RECORD_SIZE);
        valid = n > 0 && n == st.st_size && record_decode(data, n, state);
    }

    close(fd);
    if (!valid) {
        errno = EBADMSG;
    }
    return valid;
}

static bool same(const BootState *a, const BootState *b) {

    char left[RECORD_SIZE] = {0};
    char right[RECORD_SIZE] = {0};
    int n = record_encode(a, left);

    return n > 0 && n == record_encode(b, right) && !memcmp(left, right, n);
}

/* A lost newer slot might contain a spent attempt or a direct B request.
 * Never grant A a fresh attempt from a surviving older copy alone.
 */
bool cnode_load(int dir, BootState *state) {

    BootState even = {0};
    BootState odd = {0};
    BootState *newer = NULL;
    BootState *older = NULL;

    if (!absent(dir, pending)) {
        errno = EINPROGRESS;
        return false;
    }
    if (!read_slot(dir, slots[0], &even) || !read_slot(dir, slots[1], &odd)) {
        return false;
    }

    errno = EBADMSG;
    if (even.generation == 1 && odd.generation == 1) {
        if (even.mode != BOOT_READY || !same(&even, &odd)) {
            return false;
        }
        *state = even;
        return true;
    }

    if ((even.generation & 1) || !(odd.generation & 1)) {
        return false;
    }

    newer = even.generation > odd.generation ? &even : &odd;
    older = newer == &even ? &odd : &even;
    if (newer->generation - older->generation != 1 ||
        newer->repair < older->repair) {
        return false;
    }

    *state = *newer;
    return true;
}

/* A visible pending file makes an interrupted replacement fail closed. */
static bool publish(int dir, const char *name, const BootState *state) {

    int flags = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW;
    char data[RECORD_SIZE] = {0};
    int size = record_encode(state, data);
    int fd = -1;
    ssize_t written = 0;
    int error = 0;

    if (size <= 0) {
        errno = EINVAL;
        return false;
    }
    fd = openat(dir, pending, flags, 0600);
    if (fd < 0) {
        return false;
    }

    if (fsync(dir)) {
        error = errno;
    } else {
        written = write(fd, data, size);
        if (written != size) {
            error = written < 0 ? errno : EIO;
        } else if (fsync(fd)) {
            error = errno;
        }
    }
    if (close(fd) && !error) {
        error = errno;
    }

    if (!error && !renameat(dir, pending, dir, name)) {
        /* The rename is visible. Never roll it back on a sync error. */
        return !fsync(dir);
    }

    if (!error) {
        error = errno;
    }
    if (!unlinkat(dir, pending, 0)) {
        fsync(dir);
    }
    errno = error;
    return false;
}

/* Only factory init may resume an interrupted generation-one write.
 * A partial pending record must be a prefix of this exact request.
 */
static bool clear_initial(int dir, const BootState *state) {

    int flags = O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC;
    char expected[RECORD_SIZE] = {0};
    char data[RECORD_SIZE] = {0};
    struct stat st = {0};
    int size = record_encode(state, expected);
    int fd = -1;
    ssize_t n = 0;
    bool match = false;

    fd = openat(dir, pending, flags);
    if (fd < 0) {
        return errno == ENOENT;
    }
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
        st.st_uid == geteuid() && (st.st_mode & 07777) == 0600 &&
        size > 0 && st.st_size >= 0 && st.st_size <= size) {
        n = read(fd, data, sizeof(data));
        match = n == st.st_size && !memcmp(data, expected, n);
    }
    close(fd);
    if (!match) {
        errno = EEXIST;
        return false;
    }
    return !unlinkat(dir, pending, 0) && !fsync(dir);
}

bool cnode_init(int dir, const BootState *state) {

    BootState even = {0};
    bool fresh = absent(dir, slots[0]);

    if (state->generation != 1 || state->mode != BOOT_READY ||
        !absent(dir, slots[1])) {
        errno = EEXIST;
        return false;
    }
    if (!fresh && (!read_slot(dir, slots[0], &even) || !same(&even, state))) {
        errno = EEXIST;
        return false;
    }
    if (!clear_initial(dir, state)) {
        return false;
    }
    if (fresh && !publish(dir, slots[0], state)) {
        return false;
    }
    return cnode_save(dir, state);
}

bool cnode_save(int dir, const BootState *state) {

    BootState check = {0};
    unsigned slot = state->generation & 1;

    if (!publish(dir, slots[slot], state)) {
        return false;
    }

    return cnode_load(dir, &check) && same(state, &check);
}
