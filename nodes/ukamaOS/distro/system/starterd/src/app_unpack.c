/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <zlib.h>

#include "health.h"
#include "installer.h"

#define MAX_PACKAGE_BYTES (512ULL << 20)
#define MAX_TAR_BYTES     (2ULL << 30)
#define RESERVE_BYTES     (8ULL << 20)
#define MAX_MEMBERS       32768
#define MAX_LEVELS        32
#define INPUT_BLOCK_SIZE  16384

typedef struct {
    gzFile file;
    uint64_t bytes;
    char block[INPUT_BLOCK_SIZE];
} Input;

static bool enough_space(int dir, uint64_t bytes) {

    struct statvfs stat = {0};

    if (fstatvfs(dir, &stat) || !stat.f_frsize ||
        stat.f_bavail > UINT64_MAX / stat.f_frsize) {
        return false;
    }

    return (uint64_t)stat.f_bavail * stat.f_frsize >= bytes + RESERVE_BYTES;
}

/* Snapshot WIMC's file. Verify and unpack exactly the same private bytes. */
static bool copy_package(int source, int out, const char *expected) {

    EVP_MD_CTX *hash = NULL;
    unsigned char digest[EVP_MAX_MD_SIZE] = {0};
    char hex[65] = {0};
    char block[INPUT_BLOCK_SIZE] = {0};
    unsigned length = 0;
    unsigned i = 0;
    ssize_t n = 0;
    off_t total = 0;
    struct stat file = {0};
    bool ok = false;

    if (fstat(source, &file) || !S_ISREG(file.st_mode) || file.st_size <= 0 ||
        (uint64_t)file.st_size > MAX_PACKAGE_BYTES ||
        !enough_space(out, file.st_size)) {
        return false;
    }

    hash = EVP_MD_CTX_new();
    if (!hash || !EVP_DigestInit_ex(hash, EVP_sha256(), NULL)) {
        goto done;
    }

    while ((n = read(source, block, sizeof(block))) > 0) {
        total += n;
        if (total > file.st_size || write(out, block, n) != n ||
            !EVP_DigestUpdate(hash, block, n)) {
            goto done;
        }
        health_progress();
    }

    if (n || total != file.st_size ||
        !EVP_DigestFinal_ex(hash, digest, &length) ||
        length != 32 || lseek(out, 0, SEEK_SET)) {
        goto done;
    }

    for (i = 0; i < length; i++) {
        snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    }

    ok = !expected || !strcasecmp(hex, expected);

done:
    EVP_MD_CTX_free(hash);
    return ok;
}

static la_ssize_t read_tar(struct archive *reader, void *arg,
                           const void **data) {

    Input *input = arg;
    int n = 0;

    (void)reader;
    *data = input->block;
    n = gzread(input->file, input->block, sizeof(input->block));
    if (n < 0) {
        return -1;
    }
    input->bytes += n;
    if (input->bytes > MAX_TAR_BYTES) {
        return -1;
    }
    if (n) {
        health_progress();
    }
    return n;
}

static bool relative_path(const char *path) {

    const char *p = path;
    size_t size = 0;
    unsigned levels = 0;

    if (!path || !*path || *path == '/' || strlen(path) >= PATH_MAX) {
        return false;
    }

    while (*p) {
        size = strcspn(p, "/");
        if (!size || size > NAME_MAX || ++levels > MAX_LEVELS ||
            (size == 2 && !strncmp(p, "..", 2))) {
            return false;
        }
        p += size;
        if (*p) {
            p++;
        }
    }

    return true;
}

static int directory(int parent, const char *name) {

    if (!mkdirat(parent, name, 0755)) {
        if (fsync(parent)) {
            return -1;
        }
    } else if (errno != EEXIST) {
        return -1;
    }

    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW |
                  O_CLOEXEC);
}

static bool regular(struct archive *reader, struct archive_entry *entry,
                    int dir, const char *name) {

    int flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
    int64_t size = archive_entry_size(entry);
    struct stat file = {0};
    bool ok = false;
    int fd = -1;

    if (size < 0 || (uint64_t)size > MAX_TAR_BYTES ||
        archive_entry_sparse_count(entry) || !enough_space(dir, size)) {
        return false;
    }

    fd = openat(dir, name, flags, archive_entry_perm(entry) & 0755);
    if (fd < 0) {
        return false;
    }

    ok = archive_read_data_into_fd(reader, fd) == ARCHIVE_OK &&
         !fstat(fd, &file) && file.st_size == size && !fsync(fd);

    return !close(fd) && ok;
}

/* Never follow a link created by an earlier archive member. */
static bool extract(struct archive *reader, struct archive_entry *entry,
                    int root) {

    const char *path = archive_entry_pathname(entry);
    const char *target = archive_entry_symlink(entry);
    mode_t type = archive_entry_filetype(entry);
    char copy[PATH_MAX] = {0};
    char *save = NULL;
    char *name = NULL;
    char *next = NULL;
    bool ok = false;
    int dir = -1;
    int child = -1;

    if (!relative_path(path) || archive_entry_hardlink(entry)) {
        return false;
    }

    strcpy(copy, path);
    name = strtok_r(copy, "/", &save);
    dir = fcntl(root, F_DUPFD_CLOEXEC, 3);
    if (dir < 0 || !name) {
        return false;
    }
    while ((next = strtok_r(NULL, "/", &save))) {
        child = directory(dir, name);
        close(dir);
        if (child < 0) {
            return false;
        }
        dir = child;
        name = next;
    }

    if (type == AE_IFREG) {
        ok = regular(reader, entry, dir, name);
    } else if (type == AE_IFDIR) {
        child = directory(dir, name);
        if (child >= 0) {
            ok = !close(child);
        }
    } else if (type == AE_IFLNK && relative_path(target)) {
        ok = !symlinkat(target, dir, name);
    }

    ok = ok && !fsync(dir);
    close(dir);
    return ok;
}

static bool unpack(Input *input, int dir) {

    struct archive *reader = archive_read_new();
    struct archive_entry *entry = NULL;
    const void *block = NULL;
    la_ssize_t n = 0;
    int result = 0;
    unsigned count = 0;
    bool ok = false;

    if (!reader) {
        return false;
    }
    if (gzdirect(input->file) ||
        archive_read_support_format_tar(reader) != ARCHIVE_OK ||
        archive_read_open(reader, input, NULL, read_tar, NULL) != ARCHIVE_OK) {
        goto done;
    }

    while ((result = archive_read_next_header(reader, &entry)) == ARCHIVE_OK) {
        if (++count > MAX_MEMBERS || !extract(reader, entry, dir)) {
            goto done;
        }
    }

    /* tar can end before the gzip trailer. Force the CRC check. */
    if (result == ARCHIVE_EOF && count) {
        do {
            n = read_tar(reader, input, &block);
        } while (n > 0);
        ok = !n && gzeof(input->file);
    }

done:
    archive_read_free(reader);
    return ok;
}

bool app_unpack_package(int source, int destination, const char *sha256) {

    int flags = O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC;
    int fd = -1;
    Input input = {0};
    bool ok = false;

    fd = openat(destination, ".incoming", flags, 0600);
    if (fd < 0) {
        return false;
    }
    if (unlinkat(destination, ".incoming", 0) ||
        !copy_package(source, fd, sha256)) {
        close(fd);
        return false;
    }

    input.file = gzdopen(fd, "rb");
    if (!input.file) {
        close(fd);
        return false;
    }

    ok = unpack(&input, destination);
    return gzclose(input.file) == Z_OK && ok;
}
