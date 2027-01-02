/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <curl/curl.h>
#include <openssl/evp.h>

#include "firmware_vendor.h"

#ifndef CONTROLLER_VENDOR_QUALIFIED
#define CONTROLLER_VENDOR_QUALIFIED 0
#endif

#ifndef CONTROLLER_VENDOR_TEST
#define CONTROLLER_VENDOR_TEST 0
#endif

#if CONTROLLER_VENDOR_TEST == 1 && CONTROLLER_VENDOR_QUALIFIED == 1
#error "A test build cannot be qualified for Victron transfers"
#endif

#if CONTROLLER_VENDOR_TEST == 1
#ifndef CONTROLLER_VENDOR_TEST_PORT
#define CONTROLLER_VENDOR_TEST_PORT 24431
#endif
#define STRING_VALUE(x) #x
#define STRINGIFY(x) STRING_VALUE(x)
#define VENDOR_ORIGIN "https://127.0.0.1:" STRINGIFY(CONTROLLER_VENDOR_TEST_PORT) "/"
#else
#define VENDOR_ORIGIN "https://www.victronenergy.com/"
#endif

#if CONTROLLER_VENDOR_TEST == 1 || \
    (CONTROLLER_VENDOR_QUALIFIED == 1 && defined(__aarch64__))
#define DOWNLOAD_ENABLED 1
#else
#define DOWNLOAD_ENABLED 0
#endif

static atomic_bool cancelled = false;

void vendor_cancel(void) {

    atomic_store(&cancelled, true);
}

bool vendor_url_allowed(const char *url) {

    const char *allowed = "abcdefghijklmnopqrstuvwxyz"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~/";
    const char *path = NULL;
    size_t prefix = sizeof(VENDOR_ORIGIN) - 1;
    size_t length = 0;

    if (!url || strncmp(url, VENDOR_ORIGIN, prefix)) {
        return false;
    }

    path = url + prefix;
    length = strlen(path);
    if (!length || path[0] == '/' || path[length - 1] == '/' ||
        strspn(path, allowed) != length || strstr(path, "..") ||
        strstr(path, "//") || strstr(url, "/./")) {
        return false;
    }

    return true;
}

static int private_dir(const char *dir) {

    struct stat info = {0};
    int fd = -1;

    if (!dir) {
        return -1;
    }

    fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    if (fstat(fd, &info) || info.st_uid != geteuid() ||
        (info.st_mode & 0777) != 0700) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool matches_digest(int fd, const FirmwareAsset *asset) {

    unsigned char buffer[8192] = {0};
    unsigned char digest[32] = {0};
    char text[65] = {0};
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    ssize_t count = 0;
    size_t total = 0;
    size_t i = 0;
    bool match = false;

    if (!ctx || !EVP_DigestInit_ex(ctx, EVP_sha256(), NULL)) {
        goto done;
    }

    while (total < asset->size) {
        count = pread(fd, buffer, sizeof(buffer), (off_t)total);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0 || (size_t)count > asset->size - total ||
            !EVP_DigestUpdate(ctx, buffer, (size_t)count)) {
            goto done;
        }
        total += (size_t)count;
    }

    if (EVP_DigestFinal_ex(ctx, digest, NULL)) {
        for (i = 0; i < sizeof(digest); i++) {
            snprintf(text + 2 * i, 3, "%02x", digest[i]);
        }
        match = !strcmp(text, asset->sha256);
    }

done:
    EVP_MD_CTX_free(ctx);
    return match;
}

#if CONTROLLER_VENDOR_TEST != 1
/* This profile only qualifies native static executables. No private loader. */
static bool static_arm64(int fd, size_t size) {

    Elf64_Ehdr header = {0};
    Elf64_Phdr segment = {0};
    uint64_t offset = 0;
    bool executable = false;
    unsigned int i = 0;

    if (pread(fd, &header, sizeof(header), 0) != sizeof(header) ||
        memcmp(header.e_ident, ELFMAG, SELFMAG) ||
        header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_ident[EI_DATA] != ELFDATA2LSB ||
        header.e_machine != EM_AARCH64 || header.e_type != ET_EXEC ||
        header.e_phentsize != sizeof(segment) || header.e_phnum > 128 ||
        header.e_phoff > size || header.e_phnum * sizeof(segment) > size - header.e_phoff) {
        return false;
    }

    for (i = 0; i < header.e_phnum; i++) {
        offset = header.e_phoff + i * sizeof(segment);
        if (pread(fd, &segment, sizeof(segment), (off_t)offset) != sizeof(segment) ||
            segment.p_type == PT_INTERP || segment.p_type == PT_DYNAMIC ||
            segment.p_offset > size || segment.p_filesz > size - segment.p_offset) {
            return false;
        }
        if (segment.p_type == PT_LOAD && (segment.p_flags & PF_X) &&
            header.e_entry >= segment.p_vaddr &&
            header.e_entry - segment.p_vaddr < segment.p_filesz) {
            executable = true;
        }
    }
    return executable;
}
#endif

static bool verify_asset(int dir, const char *name, const FirmwareAsset *asset,
                         mode_t mode) {

    struct stat info = {0};
    bool valid = false;
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);

    if (fd < 0) {
        return false;
    }

    if (!fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
        info.st_uid == geteuid() && (info.st_mode & 07777) == mode &&
        info.st_size > 0 && (uint64_t)info.st_size == asset->size) {
        valid = matches_digest(fd, asset);
#if CONTROLLER_VENDOR_TEST != 1
        if (valid && !strcmp(name, VENDOR_TOOL)) {
            valid = static_arm64(fd, asset->size);
        }
#endif
    }
    close(fd);
    return valid;
}

static bool verified_pair(int fd, const FirmwareManifest *manifest) {

    return verify_asset(fd, VENDOR_IMAGE, &manifest->image, 0400) &&
           verify_asset(fd, VENDOR_TOOL, &manifest->tool, 0500);
}

VendorResult vendor_verify(const FirmwareManifest *manifest, const char *dir) {

    int fd = private_dir(dir);
    bool verified = false;

    if (fd >= 0) {
        verified = manifest && verified_pair(fd, manifest);
        close(fd);
    }
    return verified ? VENDOR_OK : VENDOR_VERIFY_FAILED;
}

#if DOWNLOAD_ENABLED
typedef struct {
    int fd;
    size_t remaining;
} Download;

static int cancelled_transfer(void *arg, curl_off_t total, curl_off_t received,
                              curl_off_t upload, curl_off_t sent) {

    (void)arg;
    (void)total;
    (void)received;
    (void)upload;
    (void)sent;
    return atomic_load(&cancelled);
}

static size_t write_download(char *data, size_t size, size_t count, void *arg) {

    Download *download = arg;
    size_t length = 0;
    size_t written = 0;
    ssize_t result = 0;

    if (!size || count > download->remaining / size || atomic_load(&cancelled)) {
        return 0;
    }

    length = size * count;
    while (written < length) {
        result = write(download->fd, data + written, length - written);
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result <= 0) {
            return 0;
        }
        written += (size_t)result;
    }

    download->remaining -= length;
    return length;
}

static bool fetch(int fd, const FirmwareAsset *asset) {

    Download out = {.fd = fd, .remaining = asset->size};
    CURL *curl = NULL;
    long status = 0;
    bool success = false;
#if CONTROLLER_VENDOR_TEST == 1
    const char *ca = getenv("CONTROLLER_VENDOR_TEST_CA");
#endif

    if (!vendor_url_allowed(asset->url) || atomic_load(&cancelled)) {
        return false;
    }
    curl = curl_easy_init();
    if (!curl) {
        return false;
    }

#if CONTROLLER_VENDOR_TEST == 1
    if (!ca || !*ca || curl_easy_setopt(curl, CURLOPT_CAINFO, ca)) {
        goto done;
    }
#endif
    /* Fresh handle for each pinned HTTPS URL. No redirects or proxies. */
    if (curl_easy_setopt(curl, CURLOPT_URL, asset->url) ||
        curl_easy_setopt(curl, CURLOPT_PROXY, "") ||
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) ||
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) ||
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) ||
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L) ||
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L) ||
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) ||
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cancelled_transfer) ||
        curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)asset->size) ||
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_download) ||
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out)) {
        goto done;
    }

    success = curl_easy_perform(curl) == CURLE_OK &&
              curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK &&
              status == 200 && !out.remaining && !atomic_load(&cancelled);
done:
    curl_easy_cleanup(curl);
    return success;
}

static int create_asset(int dir, const char *name) {

    return openat(dir, name, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC,
                  0600);
}
#endif

VendorResult vendor_download(const FirmwareManifest *manifest, const char *dir) {

#if DOWNLOAD_ENABLED
    int fd = -1;
    int image = -1;
    int tool = -1;
    VendorResult result = VENDOR_DOWNLOAD_FAILED;

    if (!manifest || atomic_load(&cancelled)) {
        return result;
    }
    fd = private_dir(dir);
    if (fd < 0) {
        return result;
    }

    image = create_asset(fd, VENDOR_IMAGE);
    if (image < 0) {
        goto done;
    }

    tool = create_asset(fd, VENDOR_TOOL);
    if (tool < 0 || !fetch(image, &manifest->image) || !fetch(tool, &manifest->tool)) {
        goto done;
    }

    result = VENDOR_VERIFY_FAILED;
    if (!fchmod(image, 0400) && !fchmod(tool, 0500) &&
        !fsync(image) && !fsync(tool) && !fsync(fd) && verified_pair(fd, manifest)) {
        result = VENDOR_OK;
    }

done:
    if (image >= 0) {
        close(image);
        if (result != VENDOR_OK) {
            unlinkat(fd, VENDOR_IMAGE, 0);
        }
    }
    if (tool >= 0) {
        close(tool);
        if (result != VENDOR_OK) {
            unlinkat(fd, VENDOR_TOOL, 0);
        }
    }
    close(fd);
    return result;
#else
    (void)manifest;
    (void)dir;
    return VENDOR_DISABLED;
#endif
}

int vendor_cleanup(const char *dir) {

    int fd = private_dir(dir);
    int result = 0;

    if (fd < 0) {
        return -1;
    }
    if (unlinkat(fd, VENDOR_TOOL, 0) && errno != ENOENT) {
        result = -1;
    }
    if (unlinkat(fd, VENDOR_IMAGE, 0) && errno != ENOENT) {
        result = -1;
    }
    if (fsync(fd)) {
        result = -1;
    }
    close(fd);
    return result;
}
