/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "recovery.h"

#define READ_FLAGS (O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY)
#define DIR_FLAGS  (READ_FLAGS | O_DIRECTORY)

static bool regular(const struct stat *st) {

    return S_ISREG(st->st_mode) && st->st_nlink == 1;
}

static int open_regular(int parent, const char *name) {

    struct stat st = {0};
    int fd = -1;

    /* Avoid opening devices, then recheck the actual file we obtained. */
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW)) {
        return -1;
    }
    if (!regular(&st)) {
        errno = EINVAL;
        return -1;
    }
    fd = openat(parent, name, READ_FLAGS);
    if (fd >= 0 && (fstat(fd, &st) || !regular(&st))) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    return fd;
}

static bool create_dir(int parent, const char *name) {

    if (mkdirat(parent, name, 0700)) {
        return errno == EEXIST;
    }
    return !fsync(parent);
}

/* A leading slash is relative to the supplied root, including offline A. */
static int walk(int root, const char *path, bool file, bool create) {

    char copy[PATH_MAX] = {0};
    char *save = NULL;
    char *part = NULL;
    char *next = NULL;
    const char *start = ".";
    int dir = -1;
    int child = -1;
    int error = 0;

    if (!path || !*path || strlen(path) >= sizeof(copy) ||
        (file && path[strlen(path) - 1] == '/')) {
        errno = EINVAL;
        return -1;
    }
    if (root == AT_FDCWD && *path == '/') {
        start = "/";
    }
    strcpy(copy, path);
    part = strtok_r(copy, "/", &save);
    if (!part && create) {
        errno = EINVAL;
        return -1;
    }
    dir = openat(root, start, DIR_FLAGS);
    while (dir >= 0 && part) {
        if (!strcmp(part, "..") || (create && !strcmp(part, "."))) {
            close(dir);
            errno = EINVAL;
            return -1;
        }
        next = strtok_r(NULL, "/", &save);
        if (!next && create && !create_dir(dir, part)) {
            error = errno;
            close(dir);
            errno = error;
            return -1;
        }
        if (!next && file) {
            child = open_regular(dir, part);
        } else {
            child = openat(dir, part, DIR_FLAGS);
        }
        error = errno;
        close(dir);
        errno = error;
        dir = child;
        part = next;
    }
    return dir;
}

int open_dir(int root, const char *path) {

    return walk(root, path, false, false);
}

int open_file(int root, const char *path) {

    return walk(root, path, true, false);
}

bool private_dir(const char *path, int *dir) {

    struct stat st = {0};
    int fd = -1;

    if (!dir) {
        errno = EINVAL;
        return false;
    }
    *dir = -1;
    fd = walk(AT_FDCWD, path, false, true);
    if (fd < 0) {
        return false;
    }
    if (fstat(fd, &st) || st.st_uid != geteuid() ||
        (st.st_mode & 07777) != 0700) {
        close(fd);
        errno = EPERM;
        return false;
    }
    *dir = fd;
    return true;
}

bool read_bytes(int fd, void *data, size_t size) {

    unsigned char *p = data;
    ssize_t n = 0;

    while (size) {
        n = read(fd, p, size);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (!n) {
            errno = EIO;
            return false;
        }
        if (n < 0) {
            return false;
        }
        p += n;
        size -= (size_t)n;
    }
    return true;
}

bool write_all(int fd, const void *data, size_t size) {

    const unsigned char *p = data;
    ssize_t n = 0;

    while (size) {
        n = write(fd, p, size);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (!n) {
            errno = EIO;
            return false;
        }
        if (n < 0) {
            return false;
        }
        p += n;
        size -= (size_t)n;
    }
    return true;
}

/* Never accept the prefix of an oversized or changing file. */
static char *contents(int root, const char *path, size_t limit, size_t *len) {

    struct stat st = {0};
    int fd = open_file(root, path);
    char *data = NULL;
    char extra = 0;
    ssize_t n = 0;

    if (fd < 0) {
        return NULL;
    }
    if (fstat(fd, &st)) {
        close(fd);
        return NULL;
    }
    if (st.st_size <= 0 || (uint64_t)st.st_size > limit) {
        close(fd);
        errno = EBADMSG;
        return NULL;
    }
    *len = (size_t)st.st_size;
    data = malloc(*len);
    if (!data || !read_bytes(fd, data, *len)) {
        close(fd);
        free(data);
        return NULL;
    }
    do {
        n = read(fd, &extra, 1);
    } while (n < 0 && errno == EINTR);
    if (close(fd) || n || memchr(data, 0, *len)) {
        free(data);
        errno = EBADMSG;
        return NULL;
    }
    return data;
}

bool read_line(int root, const char *path, char *value, size_t size) {

    size_t len = 0;
    char *data = contents(root, path, size, &len);
    bool ok = false;

    if (!data) {
        return false;
    }
    if (data[len - 1] == '\n') {
        len--;
    }
    if (len && len < size && !memchr(data, '\n', len) &&
        !memchr(data, '\r', len)) {
        memcpy(value, data, len);
        value[len] = '\0';
        ok = true;
    } else {
        errno = EBADMSG;
    }
    free(data);
    return ok;
}

json_t *read_json(int root, const char *path, size_t limit) {

    size_t len = 0;
    char *data = contents(root, path, limit, &len);
    json_t *object = NULL;

    if (data) {
        object = json_loadb(data, len, JSON_REJECT_DUPLICATES, NULL);
        free(data);
        if (!object) {
            errno = EBADMSG;
        }
    }
    return object;
}

/* One writer owns the directory. Replace only after the file is durable. */
bool write_json(int dir, const char *name, json_t *object) {

    int flags = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW;
    char tmp[NAME_MAX + 1] = {0};
    struct stat st = {0};
    char *data = NULL;
    int fd = -1;
    int n = 0;
    bool ok = false;

    if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") ||
        !strcmp(name, "..") || !object) {
        errno = EINVAL;
        return false;
    }
    n = snprintf(tmp, sizeof(tmp), ".%s.new", name);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return false;
    }
    if (!fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW)) {
        if (!regular(&st)) {
            errno = EINVAL;
            return false;
        }
    } else if (errno != ENOENT) {
        return false;
    }
    if (unlinkat(dir, tmp, 0) && errno != ENOENT) {
        return false;
    }
    data = json_dumps(object, JSON_COMPACT);
    if (!data) {
        return false;
    }
    fd = openat(dir, tmp, flags, 0600);
    if (fd < 0) {
        free(data);
        return false;
    }
    ok = !fchmod(fd, 0600) && write_all(fd, data, strlen(data)) && !fsync(fd);
    free(data);
    if (close(fd) || !ok || renameat(dir, tmp, dir, name)) {
        unlinkat(dir, tmp, 0);
        return false;
    }
    return !fsync(dir);
}
