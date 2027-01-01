/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <jansson.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include "firmware_vendor.h"

#define MANIFEST_LIMIT  (16U * 1024U)
#define IMAGE_LIMIT     (8U * 1024U * 1024U)
#define TOOL_LIMIT      (32U * 1024U * 1024U)

const char *vendor_reason(VendorResult result) {

    static const char *const reasons[] = {
        [VENDOR_OK]              = "ok",
        [VENDOR_NO_TARGET]       = "no_target",
        [VENDOR_BAD_SIGNATURE]   = "bad_signature",
        [VENDOR_INVALID]         = "invalid_manifest",
        [VENDOR_WRONG_PID]       = "wrong_pid",
        [VENDOR_UNKNOWN_VERSION] = "unknown_version",
        [VENDOR_CURRENT]         = "already_current",
        [VENDOR_DOWNGRADE]       = "downgrade",
        [VENDOR_UNSUPPORTED]     = "unsupported_transition",
        [VENDOR_DISABLED]        = "vendor_disabled",
        [VENDOR_DOWNLOAD_FAILED] = "download_failed",
        [VENDOR_VERIFY_FAILED]   = "verification_failed"
    };

    if ((unsigned int)result >= sizeof(reasons) / sizeof(reasons[0])) {
        return "invalid_manifest";
    }
    return reasons[result];
}

/* Read the signed bytes once. Parse the same buffer only after verification. */
static int read_file(const char *path, unsigned char *buffer, size_t limit,
                     bool trustedKey) {

    struct stat info = {0};
    int fd = -1;
    size_t total = 0;
    ssize_t count = 0;
    int result = -1;

    if (!path) {
        return -1;
    }

    fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return errno == ENOENT ? 0 : -1;
    }

    if (fstat(fd, &info) || !S_ISREG(info.st_mode) ||
        info.st_size <= 0 || (uint64_t)info.st_size > limit) {
        goto done;
    }

    if (trustedKey && (info.st_nlink != 1 || (info.st_mode & 0022) ||
                       (info.st_uid != 0 && info.st_uid != geteuid()))) {
        goto done;
    }

    while (total < (size_t)info.st_size) {
        count = read(fd, buffer + total, (size_t)info.st_size - total);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            goto done;
        }
        total += (size_t)count;
    }
    result = (int)total;

done:
    close(fd);
    return result;
}

static bool signed_release(const unsigned char *data, size_t size,
                           const char *signature, const char *publicKey) {

    unsigned char sig[64] = {0};
    unsigned char pem[4096] = {0};
    EVP_PKEY *key = NULL;
    EVP_MD_CTX *ctx = NULL;
    BIO *bio = NULL;
    bool valid = false;
    int length = read_file(publicKey, pem, sizeof(pem), true);

    if (length <= 0 || read_file(signature, sig, sizeof(sig), false) != sizeof(sig)) {
        return false;
    }

    bio = BIO_new_mem_buf(pem, length);
    if (bio) {
        key = PEM_read_bio_PUBKEY(bio, NULL, NULL, NULL);
    }

    ctx = EVP_MD_CTX_new();
    if (ctx && key && EVP_PKEY_base_id(key) == EVP_PKEY_ED25519 &&
        EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, key) == 1) {
        valid = EVP_DigestVerify(ctx, sig, sizeof(sig), data, size) == 1;
    }

    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    BIO_free(bio);
    return valid;
}

/* Only canonical release FW values are eligible. Never interpret RC or FWE. */
static int release_number(const char *text) {

    size_t len = text ? strlen(text) : 0;

    if (len < 3 || len > 4 || text[0] == '0' ||
        strspn(text, "0123456789") != len) {
        return 0;
    }

    return (int)strtol(text, NULL, 10);
}

VendorResult vendor_check(const FirmwareManifest *manifest, const char *pid,
                          const char *version) {

    int installed = release_number(version);
    int target = manifest ? release_number(manifest->target) : 0;
    size_t i = 0;

    if (!target) {
        return VENDOR_NO_TARGET;
    }
    if (!pid || strcasecmp(pid, manifest->pid)) {
        return VENDOR_WRONG_PID;
    }
    if (!installed) {
        return VENDOR_UNKNOWN_VERSION;
    }
    if (installed == target) {
        return VENDOR_CURRENT;
    }
    if (installed > target) {
        return VENDOR_DOWNGRADE;
    }
    for (i = 0; i < manifest->fromCount; i++) {
        if (!strcmp(version, manifest->from[i])) {
            return VENDOR_OK;
        }
    }
    return VENDOR_UNSUPPORTED;
}

static bool read_versions(FirmwareManifest *manifest, const json_t *versions,
                          const char *target) {

    int number = release_number(target);
    size_t count = json_array_size(versions);
    const char *version = NULL;
    int from = 0;
    size_t i = 0;
    size_t j = 0;

    if (!number || !count || count > VENDOR_MAX_FROM) {
        return false;
    }
    for (i = 0; i < count; i++) {
        version = json_string_value(json_array_get(versions, i));
        from = release_number(version);
        if (!from || from >= number) {
            return false;
        }
        for (j = 0; j < i; j++) {
            if (!strcmp(manifest->from[j], version)) {
                return false;
            }
        }
        snprintf(manifest->from[i], sizeof(manifest->from[i]), "%s", version);
    }

    manifest->fromCount = count;
    snprintf(manifest->target, sizeof(manifest->target), "%s", target);
    return true;
}

static bool read_asset(FirmwareAsset *asset, const char *url,
                       const char *sha, json_int_t bytes, size_t limit) {

    if (bytes <= 0 || (uint64_t)bytes > limit ||
        strlen(sha) != 64 || strspn(sha, "0123456789abcdef") != 64 ||
        strlen(url) >= sizeof(asset->url) || !vendor_url_allowed(url)) {
        return false;
    }

    snprintf(asset->url, sizeof(asset->url), "%s", url);
    snprintf(asset->sha256, sizeof(asset->sha256), "%s", sha);
    asset->size = (size_t)bytes;
    return true;
}

static bool read_settings(FirmwareSettings *settings, json_t *obj) {

    json_int_t voltage = 0;
    json_int_t type = 0;
    json_int_t absorption = 0;
    json_int_t floatCv = 0;
    json_int_t current = 0;
    json_int_t equalization = 0;
    json_int_t mode = 0;
    json_int_t network = 0;

    if (json_unpack_ex(obj, NULL, JSON_STRICT, "{s:I,s:I,s:I,s:I,s:I,s:I,s:I,s:I}",
                       "nominal_v", &voltage, "battery_type", &type,
                       "absorption_cv", &absorption, "float_cv", &floatCv,
                       "max_current_da", &current, "equalization_days", &equalization,
                       "device_mode", &mode, "network_mode", &network)) {
        return false;
    }

    if (voltage != 48 || type < 0 || type > UINT8_MAX ||
        absorption <= 0 || absorption > UINT16_MAX ||
        floatCv <= 0 || floatCv > absorption || current <= 0 || current > 450 ||
        equalization != 0 || (mode != 0 && mode != 1 && mode != 4) ||
        network < 0 || network > UINT8_MAX) {
        return false;
    }

    settings->nominalV = (uint16_t)voltage;
    settings->batteryType = (uint16_t)type;
    settings->absorptionCv = (uint16_t)absorption;
    settings->floatCv = (uint16_t)floatCv;
    settings->maxCurrentDa = (uint16_t)current;
    settings->equalizationDays = (uint16_t)equalization;
    settings->deviceMode = (uint16_t)mode;
    settings->networkMode = (uint16_t)network;
    return true;
}

static bool read_updater(FirmwareManifest *manifest, json_t *obj) {

    const char *name = NULL;
    const char *version = NULL;
    const char *arch = NULL;
    const char *runtime = NULL;
    const char *url = NULL;
    const char *sha = NULL;
    json_int_t bytes = 0;
    const char *expected = !strcmp(manifest->format, "dup") ? "dup" : "xupd";

    if (json_unpack_ex(obj, NULL, JSON_STRICT, "{s:s,s:s,s:s,s:s,s:s,s:I,s:s}",
                       "name", &name, "version", &version, "architecture", &arch,
                       "runtime", &runtime, "url", &url,
                       "size_bytes", &bytes, "sha256", &sha)) {
        return false;
    }

    if (strcmp(name, expected) || strcmp(arch, "linux-arm64") ||
        strcmp(runtime, "static") || !version[0] ||
        strlen(version) >= sizeof(manifest->updaterVersion) ||
        strspn(version, "0123456789.") != strlen(version) ||
        version[0] == '.' || version[strlen(version) - 1] == '.' ||
        strstr(version, "..") || !strcmp(url, manifest->image.url) ||
        !read_asset(&manifest->tool, url, sha, bytes, TOOL_LIMIT)) {
        return false;
    }

    snprintf(manifest->updater, sizeof(manifest->updater), "%s", name);
    snprintf(manifest->updaterVersion, sizeof(manifest->updaterVersion), "%s", version);
    return true;
}

static bool read_manifest(FirmwareManifest *manifest, json_t *obj) {

    const char *source = NULL;
    const char *pid = NULL;
    const char *target = NULL;
    const char *format = NULL;
    const char *url = NULL;
    const char *sha = NULL;
    const char *expected = NULL;
    const char *suffix = NULL;
    json_int_t bytes = 0;
    json_t *versions = NULL;
    json_t *updater = NULL;
    json_t *settings = NULL;

    if (json_unpack_ex(obj, NULL, JSON_STRICT, "{s:s,s:s,s:o,s:s,s:s,s:s,s:I,s:s,s:o,s:o}",
                       "source", &source, "pid", &pid, "from_versions", &versions,
                       "target_version", &target, "format", &format, "firmware_url", &url,
                       "size_bytes", &bytes, "sha256", &sha,
                       "updater", &updater, "settings", &settings)) {
        return false;
    }

    if (strcmp(source, "VENDOR") ||
        (strcmp(pid, "0xA061") && strcmp(pid, "0xA06A") && strcmp(pid, "0xA073"))) {
        return false;
    }

    expected = !strcmp(pid, "0xA06A") ? "xup" : "dup";
    suffix = strrchr(url, '.');
    if (strcmp(format, expected) || !suffix || strcmp(suffix + 1, expected) ||
        !read_asset(&manifest->image, url, sha, bytes, IMAGE_LIMIT) ||
        !read_versions(manifest, versions, target) ||
        !read_settings(&manifest->settings, settings)) {
        return false;
    }

    snprintf(manifest->pid, sizeof(manifest->pid), "%s", pid);
    snprintf(manifest->format, sizeof(manifest->format), "%s", format);
    return read_updater(manifest, updater);
}

VendorResult vendor_load(FirmwareManifest *manifest, const char *path,
                         const char *signature, const char *publicKey) {

    unsigned char data[MANIFEST_LIMIT] = {0};
    unsigned char hash[32] = {0};
    json_t *obj = NULL;
    int length = 0;
    size_t i = 0;
    bool valid = false;

    if (!manifest) {
        return VENDOR_INVALID;
    }
    memset(manifest, 0, sizeof(*manifest));
    length = read_file(path, data, sizeof(data), false);
    if (length == 0) {
        return VENDOR_NO_TARGET;
    }
    if (length < 0) {
        return VENDOR_INVALID;
    }
    if (!signed_release(data, (size_t)length, signature, publicKey)) {
        return VENDOR_BAD_SIGNATURE;
    }

    obj = json_loadb((const char *)data, (size_t)length, JSON_REJECT_DUPLICATES, NULL);
    valid = obj && read_manifest(manifest, obj);
    json_decref(obj);
    if (!valid || !EVP_Digest(data, (size_t)length, hash, NULL, EVP_sha256(), NULL)) {
        memset(manifest, 0, sizeof(*manifest));
        return VENDOR_INVALID;
    }
    for (i = 0; i < sizeof(hash); i++) {
        snprintf(manifest->digest + 2 * i, 3, "%02x", hash[i]);
    }
    return VENDOR_OK;
}
