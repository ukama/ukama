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
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* Read one complete line. Never compare a truncated kernel argument. */
static bool read_line(const char *path, char *line, size_t size) {

    FILE *file = NULL;
    size_t len = 0;
    bool ok = false;

    file = fopen(path, "re");
    if (!file) {
        return false;
    }

    if (fgets(line, size, file)) {
        len = strlen(line);
        ok = len && line[len - 1] == '\n' && fgetc(file) == EOF;
        if (ok) {
            line[len - 1] = '\0';
        }
    }

    if (ferror(file) || !ok) {
        errno = EINVAL;
        ok = false;
    }
    fclose(file);
    return ok;
}

bool board_release(const char *expected) {

    char release[132] = {0};

    if (!read_line(BCTL_RELEASE_FILE, release, sizeof(release))) {
        return false;
    }
    if (strcmp(release, expected)) {
        errno = ESTALE;
        return false;
    }

    return true;
}

static bool identify(Board *board) {

    char cmdline[4096] = {0};
    char *save = NULL;
    char *arg = NULL;
    const char *name = NULL;
    const char *root = NULL;
    const char *selection = NULL;

    if (!read_line(BCTL_PROC_DIR "/cmdline", cmdline, sizeof(cmdline))) {
        return false;
    }

    errno = EINVAL;
    arg = strtok_r(cmdline, " \t", &save);
    while (arg) {
        if (!strncmp(arg, "ukama.board=", 12)) {
            if (name) {
                return false;
            }
            name = arg + 12;
        } else if (!strncmp(arg, "ukama.root=", 11)) {
            if (root) {
                return false;
            }
            root = arg + 11;
        } else if (!strncmp(arg, "ukama.state=", 12)) {
            if (selection) {
                return false;
            }
            selection = arg + 12;
        }
        arg = strtok_r(NULL, " \t", &save);
    }

    if (!name) {
        name = BCTL_BOARD;
    }
    if (strcmp(BCTL_BOARD, "auto") && strcmp(BCTL_BOARD, name)) {
        return false;
    }

    board->cnode = !strcmp(name, "cnode");
    board->anode = !strcmp(name, "anode");
    if (!board->cnode && !board->anode && strcmp(name, "com")) {
        return false;
    }

    strcpy(board->name, name);
    if (!root && !selection) {
        return true;
    }
    if (board->cnode || !root || !selection || strlen(root) != 1) {
        return false;
    }
    if (*root != 'A' && *root != 'B') {
        return false;
    }

    board->root = *root;
    return boot_token(board->selection, sizeof(board->selection), selection);
}

/* A missing DATA mount must never create a second state on the rootfs. */
static bool check_data(bool factory, dev_t *device) {

    struct stat parent = {0};
    struct stat data = {0};
    struct stat boot = {0};

    if (stat(BCTL_DATA_DIR "/..", &parent) || lstat(BCTL_DATA_DIR, &data)) {
        return false;
    }
    if (!S_ISDIR(data.st_mode) || data.st_dev == parent.st_dev) {
        errno = ENODEV;
        return false;
    }

    if (factory && mkdir(BOOT_DIR, 0700) && errno != EEXIST) {
        return false;
    }
    if (lstat(BOOT_DIR, &boot)) {
        return false;
    }
    if (!S_ISDIR(boot.st_mode) || boot.st_dev != data.st_dev ||
        boot.st_uid != geteuid() || (boot.st_mode & 0022)) {
        errno = EPERM;
        return false;
    }

    *device = data.st_dev;
    return true;
}

static bool lock_dir(Board *board, const char *path, dev_t device) {

    struct stat st = {0};
    int fd = -1;
    int error = 0;

    fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return false;
    }

    if (fstat(fd, &st)) {
        goto fail;
    }
    if (st.st_dev != device || st.st_uid != geteuid() ||
        (st.st_mode & 0022)) {
        errno = EPERM;
        goto fail;
    }
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        goto fail;
    }

    board->dir = fd;
    return true;

fail:
    error = errno;
    close(fd);
    errno = error;
    return false;
}

/* CNode keeps the current root in tmpfs, across switch_root. */
static bool read_marker(Board *board) {

    char line[72] = {0};
    size_t len = strlen(board->id);

    if (!read_line(RUNTIME_DIR "/root", line, sizeof(line))) {
        return errno == ENOENT;
    }
    if (strlen(line) != len + 2 || strncmp(line, board->id, len) ||
        line[len] != ' ' || !strchr("AB", line[len + 1])) {
        errno = ESTALE;
        return false;
    }

    board->root = line[len + 1];
    return true;
}

bool board_mark(const Board *board, char root) {

    const char *path = RUNTIME_DIR "/root.new";
    int flags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW;
    int fd = -1;
    int size = 0;

    fd = open(path, flags, 0600);
    if (fd < 0) {
        return false;
    }
    size = dprintf(fd, "%s %c\n", board->id, root);
    if (close(fd) || size != (int)strlen(board->id) + 3) {
        return false;
    }

    return rename(path, RUNTIME_DIR "/root") == 0;
}

bool board_open(Board *board, bool factory) {

    const char *path = BOOT_DIR;
    const char *id = BCTL_PROC_DIR "/sys/kernel/random/boot_id";
    struct stat st = {0};
    dev_t device = 0;

    if (!identify(board) || !read_line(id, board->id, sizeof(board->id))) {
        return false;
    }
    if (strlen(board->id) != 36 ||
        strspn(board->id, "0123456789abcdef-") != 36) {
        errno = EINVAL;
        return false;
    }

    if (board->anode || board->cnode) {
        if (mkdir(RUNTIME_DIR, 0700) && errno != EEXIST) {
            return false;
        }
        if (lstat(RUNTIME_DIR, &st) || !S_ISDIR(st.st_mode) ||
            st.st_uid != geteuid() || (st.st_mode & 0077)) {
            errno = EPERM;
            return false;
        }
    }

    if (board->anode) {
        return lock_dir(board, RUNTIME_DIR, st.st_dev);
    }

    if (!check_data(factory, &device)) {
        return false;
    }

    if (board->cnode) {
        path = STATE_DIR;
        if (factory && mkdir(path, 0700) && errno != EEXIST) {
            return false;
        }
    }

    if (!lock_dir(board, path, device)) {
        return false;
    }
    if (board->cnode && !read_marker(board)) {
        close(board->dir);
        return false;
    }

    return true;
}
