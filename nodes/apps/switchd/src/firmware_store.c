/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#define _GNU_SOURCE
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#include <openssl/evp.h>

#include "firmware_store.h"
#include "site.h"

/* Keep the last (possibly empty) TFTP block inside the 16-bit block space. */
#define MAX_IMAGE_SIZE (65535 * 512 - 1)

static int open_file(const char *dir, const char *name, off_t limit) {

    char path[PATH_MAX] = {0};
    struct stat st = {0};
    int fd = -1;
    int len = snprintf(path, sizeof(path), "%s/%s", dir, name);

    if (*dir != '/' || len < 1 || (size_t)len >= sizeof(path)) {
        errno = EINVAL;
        return -1;
    }
    fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
                    st.st_size <= 0 || st.st_size > limit)) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    return fd;
}

static bool get_text(JsonObj *root, const char *key, char *dst, size_t size) {

    JsonObj *item = json_object_get(root, key);
    const char *value = json_string_value(item);
    size_t len = json_string_length(item);

    if (!value || !len || len >= size || strlen(value) != len) {
        return false;
    }
    memcpy(dst, value, len + 1);
    return true;
}

static bool image_metadata(JsonObj *obj, SwitchFirmware *fw) {

    json_int_t size = json_integer_value(json_object_get(obj, "size"));

    if (size <= 0 || size > MAX_IMAGE_SIZE ||
        !get_text(obj, "filename", fw->tftpFilename, sizeof(fw->tftpFilename)) ||
        strcmp(fw->tftpFilename, "tycon.bin") ||
        !get_text(obj, "version", fw->version, sizeof(fw->version)) ||
        !get_text(obj, "from", fw->from, sizeof(fw->from)) ||
        !get_text(obj, "sha256", fw->sha256, sizeof(fw->sha256)) ||
        strlen(fw->sha256) != 64 ||
        strspn(fw->sha256, "0123456789abcdef") != 64) {
        return false;
    }
    fw->size = (off_t)size;
    return true;
}

/* Only the installed app supplies the release metadata. The HTTP client
 * cannot select a path, digest, TFTP peer or source version. */
bool firmware_manifest(const char *dir, SwitchFirmware *fw) {

    int fd = open_file(dir, "manifest.json", 4096);
    JsonObj *obj = NULL;
    bool ok = false;

    if (fd < 0) {
        return false;
    }
    obj = json_loadfd(fd, JSON_REJECT_DUPLICATES, NULL);
    close(fd);
    ok = json_object_size(obj) == 5 && image_metadata(obj, fw);
    json_decref(obj);
    return ok;
}

/* Hash the exact bytes being copied. Serve only a sealed snapshot so even
 * replacing the app directory during a pull cannot change the image. */
int firmware_image(const char *dir, const SwitchFirmware *fw) {

    int file = open_file(dir, fw->tftpFilename, MAX_IMAGE_SIZE);
    int image = -1;
    int result = -1;
    EVP_MD_CTX *hash = NULL;
    unsigned char data[16384] = {0};
    unsigned char digest[EVP_MAX_MD_SIZE] = {0};
    char hex[65] = {0};
    unsigned int len = 0;
    unsigned int i = 0;
    off_t total = 0;
    ssize_t count = 0;

    if (file < 0) {
        return -1;
    }
    image = memfd_create("tycon", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    hash = EVP_MD_CTX_new();
    if (image < 0 || !hash || EVP_DigestInit_ex(hash, EVP_sha256(), NULL) != 1) {
        goto done;
    }
    while ((count = read(file, data, sizeof(data))) > 0) {
        total += count;
        if (total > fw->size || write(image, data, count) != count ||
            EVP_DigestUpdate(hash, data, count) != 1) {
            goto done;
        }
    }
    if (count != 0 || total != fw->size ||
        EVP_DigestFinal_ex(hash, digest, &len) != 1 || len != 32) {
        goto done;
    }
    for (i = 0; i < len; i++) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    if (!strcmp(hex, fw->sha256) &&
        fcntl(image, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW |
              F_SEAL_SHRINK | F_SEAL_SEAL) == 0) {
        result = image;
    }
done:
    if (image >= 0 && result < 0) {
        close(image);
    }
    EVP_MD_CTX_free(hash);
    close(file);
    return result;
}

/* Same atomic write, fsync and rename as the existing radio decision. */
bool firmware_save(const SwitchFirmware *fw) {

    char path[PATH_MAX] = {0};
    JsonObj *obj = NULL;
    int len = snprintf(path, sizeof(path), "%s/firmware.json", site_dir());
    bool ok = false;

    if (path[0] != '/' || len <= 0 || (size_t)len >= sizeof(path)) {
        return false;
    }
    obj = json_pack("{s:I,s:i,s:s,s:s,s:s,s:s,s:s,s:I,s:i,s:I,s:I,s:s}",
                    "request_id", (json_int_t)fw->requestId,
                    "state", (int)fw->state, "serial", fw->serial,
                    "from", fw->from, "version", fw->version,
                    "filename", fw->tftpFilename, "sha256", fw->sha256,
                    "size", (json_int_t)fw->size, "status", fw->executeStatus,
                    "staged", (json_int_t)fw->stagedAt,
                    "updated", (json_int_t)fw->updatedAt, "detail", fw->detail);
    ok = obj && site_write(path, obj);
    json_decref(obj);
    return ok;
}

bool firmware_load(SwitchFirmware *fw) {

    int fd = open_file(site_dir(), "firmware.json", 4096);
    JsonObj *obj = NULL;
    json_int_t id = 0;
    json_int_t state = 0;
    json_int_t status = 0;
    json_int_t staged = 0;
    json_int_t updated = 0;
    bool ok = false;

    if (fd < 0) {
        return errno == ENOENT;
    }
    obj = json_loadfd(fd, JSON_REJECT_DUPLICATES, NULL);
    close(fd);
    if (json_unpack(obj, "{s:I,s:I,s:I,s:I,s:I}", "request_id", &id,
                    "state", &state, "status", &status, "staged", &staged,
                    "updated", &updated) == 0 && id > 0 &&
        state >= SWITCHD_FW_APPLYING && state <= SWITCHD_FW_UNCERTAIN &&
        status >= 0 && status <= 6 && staged > 0 && updated > 0 &&
        image_metadata(obj, fw) &&
        get_text(obj, "serial", fw->serial, sizeof(fw->serial)) &&
        get_text(obj, "detail", fw->detail, sizeof(fw->detail))) {
        fw->state = (SwitchdFirmwareState)state;
        fw->requestId = id;
        fw->executeStatus = (int)status;
        fw->stagedAt = (time_t)staged;
        fw->updatedAt = (time_t)updated;
        ok = true;
    }
    json_decref(obj);
    return ok;
}
