/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef FIRMWARE_VENDOR_H
#define FIRMWARE_VENDOR_H

#include <stdbool.h>
#include <stddef.h>

#include "firmware_serial.h"

#define VENDOR_IMAGE "firmware"
#define VENDOR_TOOL  "updater"
#define VENDOR_MAX_FROM 8

typedef struct {
    char   url[512];
    char   sha256[65];
    size_t size;
} FirmwareAsset;

typedef struct {
    char pid[16];
    char target[16];
    char from[VENDOR_MAX_FROM][16];
    size_t fromCount;
    char format[8];
    char updater[8];
    char updaterVersion[32];
    char digest[65];
    FirmwareAsset image;
    FirmwareAsset tool;
    FirmwareSettings settings;
} FirmwareManifest;

typedef enum {
    VENDOR_OK,
    VENDOR_NO_TARGET,
    VENDOR_BAD_SIGNATURE,
    VENDOR_INVALID,
    VENDOR_WRONG_PID,
    VENDOR_UNKNOWN_VERSION,
    VENDOR_CURRENT,
    VENDOR_DOWNGRADE,
    VENDOR_UNSUPPORTED,
    VENDOR_DISABLED,
    VENDOR_DOWNLOAD_FAILED,
    VENDOR_VERIFY_FAILED
} VendorResult;

bool vendor_url_allowed(const char *url);

/* The detached Ed25519 signature covers the exact bytes at path. */
VendorResult vendor_load(FirmwareManifest *manifest, const char *path,
                         const char *signature, const char *publicKey);
VendorResult vendor_check(const FirmwareManifest *manifest, const char *pid,
                          const char *version);
const char *vendor_reason(VendorResult result);

/* The caller owns a private 0700 directory for this job. */
VendorResult vendor_download(const FirmwareManifest *manifest, const char *dir);
VendorResult vendor_verify(const FirmwareManifest *manifest, const char *dir);
int vendor_cleanup(const char *dir);
void vendor_cancel(void);

#endif /* FIRMWARE_VENDOR_H */
