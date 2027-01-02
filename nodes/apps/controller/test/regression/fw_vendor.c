/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* The Python fixture supplies all keys, URLs and test artifacts locally. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <curl/curl.h>

#include "firmware_vendor.h"

static void *cancel_download(void *arg) {

    (void)arg;
    usleep(250000);
    vendor_cancel();
    return NULL;
}

int main(int argc, char **argv) {

    FirmwareManifest manifest = {0};
    VendorResult result = VENDOR_INVALID;
    pthread_t worker = 0;
    bool cancel = false;

    if (argc < 2 || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        return 1;
    }

    result = vendor_load(&manifest, "manifest.json", "manifest.sig", "public.pem");
    if (result == VENDOR_OK) {
        if (!strcmp(argv[1], "check") && argc == 4) {
            result = vendor_check(&manifest, argv[2], argv[3]);
        } else if (!strcmp(argv[1], "verify")) {
            result = vendor_verify(&manifest, "stage");
        } else if (!strcmp(argv[1], "cleanup")) {
            if (vendor_cleanup("stage")) {
                result = VENDOR_INVALID;
            }
        } else if (!strcmp(argv[1], "download") || !strcmp(argv[1], "cancel")) {
            cancel = !strcmp(argv[1], "cancel");
            if (cancel && pthread_create(&worker, NULL, cancel_download, NULL)) {
                return 1;
            }
            result = vendor_download(&manifest, "stage");
            if (cancel) {
                pthread_join(worker, NULL);
            }
        }
    }

    puts(vendor_reason(result));
    curl_global_cleanup();
    return 0;
}
