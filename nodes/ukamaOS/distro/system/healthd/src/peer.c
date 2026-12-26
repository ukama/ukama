/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "healthd.h"
#include "settings.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <inttypes.h>
#include <limits.h>
#include <netinet/tcp.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Only IPv4 sockets accepting connections to 127.0.0.1 are eligible.
 * Two matching listeners make the source of a reply ambiguous.
 */
static uint64_t listener(unsigned port) {

    FILE *file = NULL;
    char line[512] = {0};
    unsigned addr = 0;
    unsigned local = 0;
    unsigned state = 0;
    uint64_t inode = 0;
    uint64_t found = 0;
    int fields = 0;

    file = fopen(HEALTH_LIVE_PROC "/net/tcp", "re");
    if (!file) {
        return 0;
    }

    if (!fgets(line, sizeof(line), file) || !strstr(line, "local_address")) {
        fclose(file);
        return 0;
    }

    while (fgets(line, sizeof(line), file)) {
        fields = sscanf(line, "%*s %8x:%4x %*s %2x "
                        "%*s %*s %*s %*s %*s %" SCNu64,
                        &addr, &local, &state, &inode);
        if (fields != 4 || !strchr(line, '\n')) {
            found = 0;
            break;
        }
        if (state != TCP_LISTEN || local != port) {
            continue;
        }
        if (addr != INADDR_ANY && addr != htonl(INADDR_LOOPBACK)) {
            continue;
        }
        if (!inode || found) {
            found = 0;
            break;
        }
        found = inode;
    }

    if (ferror(file)) {
        found = 0;
    }
    fclose(file);
    return found;
}

static bool owns_socket(DIR *dir, uint64_t inode) {

    struct dirent *entry = NULL;
    char socket[48] = {0};
    char link[48] = {0};
    ssize_t size = 0;
    int length = 0;

    length = snprintf(socket, sizeof(socket), "socket:[%" PRIu64 "]", inode);
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }

        size = readlinkat(dirfd(dir), entry->d_name, link, sizeof(link));
        if (size == length && !memcmp(link, socket, length)) {
            return true;
        }
    }

    return false;
}

bool starter_peer(pid_t pid, unsigned port) {

    struct stat expected = {0};
    struct stat actual = {0};
    char path[PATH_MAX] = {0};
    DIR *dir = NULL;
    uint64_t inode = 0;
    int length = 0;
    bool ok = false;

    if (pid <= 0 || !port || port > 65535) {
        return false;
    }
    if (stat(HEALTH_STARTER_BIN, &expected) || !S_ISREG(expected.st_mode)) {
        return false;
    }

    length = snprintf(path, sizeof(path), "%s/%ld/fd",
                      HEALTH_LIVE_PROC, (long)pid);
    if (length < 0 || (size_t)length >= sizeof(path)) {
        return false;
    }

    dir = opendir(path);
    if (!dir) {
        return false;
    }

    /* Pin the process directory while checking its image and descriptors. */
    if (!fstatat(dirfd(dir), "../exe", &actual, 0) &&
        actual.st_dev == expected.st_dev && actual.st_ino == expected.st_ino) {
        inode = listener(port);
        ok = inode && owns_socket(dir, inode);
    }
    closedir(dir);
    return ok;
}
