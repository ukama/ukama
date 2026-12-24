/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "recovery.h"

#if REC_CONNECT_SEC < 1 || REC_DOWNLOAD_SEC < 1
#error Recovery requires positive network timeouts
#endif

static const char partial[] = ".download";

typedef struct {
    int fd;
    uint64_t left;
    int error;
} Transfer;

/* Hash the same descriptor used to install the package or read back A. */
bool verify_digest(int fd, const Repair *job) {

    unsigned char digest[EVP_MAX_MD_SIZE] = {0};
    char hex[65] = {0};
    char block[65536] = {0};
    EVP_MD_CTX *ctx = NULL;
    uint64_t left = job->size;
    unsigned length = 0;
    unsigned i = 0;
    size_t size = 0;
    int error = EIO;

    if (lseek(fd, 0, SEEK_SET)) {
        return false;
    }
    ctx = EVP_MD_CTX_new();
    if (!ctx || !EVP_DigestInit_ex(ctx, EVP_sha256(), NULL)) {
        goto done;
    }
    while (left) {
        size = left < sizeof(block) ? (size_t)left : sizeof(block);
        if (!read_bytes(fd, block, size) ||
            !EVP_DigestUpdate(ctx, block, size)) {
            goto done;
        }
        left -= size;
        health_progress();
    }
    if (!EVP_DigestFinal_ex(ctx, digest, &length) || length != 32) {
        goto done;
    }
    for (i = 0; i < length; i++) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    error = strcmp(hex, job->sha256) ? EBADMSG : 0;

done:
    EVP_MD_CTX_free(ctx);
    if (lseek(fd, 0, SEEK_SET)) {
        return false;
    }
    errno = error;
    return !error;
}

static int cached(int dir, const Repair *job) {

    struct stat st = {0};
    int fd = open_file(dir, job->sha256);
    int error = 0;

    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st)) {
        error = errno;
    } else if (st.st_uid != geteuid() || (st.st_mode & 0022)) {
        error = EPERM;
    } else if ((uint64_t)st.st_size != job->size) {
        error = EBADMSG;
    } else if (!verify_digest(fd, job)) {
        error = errno;
    }
    if (error) {
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

static size_t receive(char *bytes, size_t unit, size_t count, void *arg) {

    Transfer *transfer = arg;
    size_t size = 0;

    if (unit && count > transfer->left / unit) {
        transfer->error = EBADMSG;
        return 0;
    }
    size = unit * count;
    if (!write_all(transfer->fd, bytes, size)) {
        transfer->error = errno ? errno : EIO;
        return 0;
    }
    transfer->left -= size;
    health_progress();
    return size;
}

/* The network can be idle while the bounded connection attempt runs. */
static int waiting(void *arg, curl_off_t total, curl_off_t done,
                   curl_off_t sent, curl_off_t uploaded) {

    (void)arg;
    (void)total;
    (void)done;
    (void)sent;
    (void)uploaded;
    health_progress();
    return 0;
}

static bool configure(CURL *curl, const Repair *job, Transfer *out) {

    if (*REC_CA_FILE && curl_easy_setopt(curl, CURLOPT_CAINFO, REC_CA_FILE)) {
        return false;
    }
#if LIBCURL_VERSION_NUM >= 0x075500
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https")) {
#else
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS)) {
#endif
        return false;
    }
    return !curl_easy_setopt(curl, CURLOPT_URL, job->url) &&
           !curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) &&
           !curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) &&
           !curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) &&
           !curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L) &&
           !curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT,
                             (long)REC_CONNECT_SEC) &&
           !curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long)REC_DOWNLOAD_SEC) &&
           !curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 128L) &&
           !curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L) &&
           !curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE,
                             (curl_off_t)job->size) &&
           !curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, waiting) &&
           !curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) &&
           !curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive) &&
           !curl_easy_setopt(curl, CURLOPT_WRITEDATA, out);
}

static bool download(int fd, const Repair *job) {

    Transfer transfer = {.fd = fd, .left = job->size};
    CURL *curl = curl_easy_init();
    CURLcode result = CURLE_FAILED_INIT;
    long status = 0;

    if (!curl) {
        errno = ENOMEM;
        return false;
    }
    if (!configure(curl, job, &transfer)) {
        curl_easy_cleanup(curl);
        errno = EINVAL;
        return false;
    }
    result = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);

    if (transfer.error) {
        errno = transfer.error;
    } else if (result == CURLE_FILESIZE_EXCEEDED) {
        errno = EBADMSG;
    } else if (result != CURLE_OK || status != 200) {
        errno = EAGAIN;
    } else if (transfer.left) {
        errno = EBADMSG;
    } else {
        return true;
    }
    return false;
}

/* The agent holds the run lock. Discard only its private partial download. */
static int temporary(int dir, uint64_t size) {

    struct statvfs space = {0};
    struct stat st = {0};
    uint64_t available = 0;
    uint64_t reserve = REC_RESERVE_BYTES;
    int flags = O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW;

    if (!fstatat(dir, partial, &st, AT_SYMLINK_NOFOLLOW)) {
        if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
            st.st_nlink != 1 || (st.st_mode & 0077)) {
            errno = EPERM;
            return -1;
        }
        if (unlinkat(dir, partial, 0)) {
            return -1;
        }
    } else if (errno != ENOENT) {
        return -1;
    }

    if (fstatvfs(dir, &space)) {
        return -1;
    }
    if (!space.f_frsize || space.f_bavail > UINT64_MAX / space.f_frsize) {
        errno = EOVERFLOW;
        return -1;
    }
    available = (uint64_t)space.f_bavail * space.f_frsize;
    if (size > available || available - size < reserve) {
        errno = ENOSPC;
        return -1;
    }
    return openat(dir, partial, flags, 0600);
}

int artifact_open(int dir, int data, const Repair *job) {

    int fd = cached(dir, job);
    int error = 0;

    if (fd < 0 && dir != data) {
        error = errno;
        fd = cached(data, job);
        if (fd < 0 && errno == ENOENT) {
            errno = error;
        }
    }
    if (fd >= 0 || !job->url || (errno != ENOENT && errno != EBADMSG)) {
        return fd;
    }

    fd = temporary(data, job->size);
    if (fd < 0) {
        return -1;
    }
    if (!download(fd, job) || fsync(fd) || !verify_digest(fd, job) ||
        renameat(data, partial, data, job->sha256)) {
        error = errno;
        close(fd);
        unlinkat(data, partial, 0);
        errno = error;
        return -1;
    }
    if (fsync(data)) {
        error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}
