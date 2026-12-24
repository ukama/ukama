/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "boot_internal.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *boot_mode(BootMode mode) {

    static const char *const names[] = {
        "recovery", "ready", "normal", "requested",
        "armed", "trial", "confirmed"
    };

    if ((unsigned)mode > BOOT_CONFIRMED) {
        return "invalid";
    }

    return names[mode];
}

bool boot_token(char *dest, size_t size, const char *value) {

    const char *allowed = "0123456789abcdefghijklmnopqrstuvwxyz"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ._:+-";
    size_t len = 0;

    if (!value || !*value || !strcmp(value, "-")) {
        return false;
    }

    len = strnlen(value, size);
    if (len == size || strspn(value, allowed) != len) {
        return false;
    }

    memcpy(dest, value, len + 1);
    return true;
}

static bool valid(const BootState *s) {

    char text[129] = {0};
    bool reason = s->mode == BOOT_RECOVERY || s->mode == BOOT_REQUESTED;

    if (!s->generation || !boot_token(text, sizeof(text), s->release)) {
        return false;
    }

    if (s->mode == BOOT_READY) {
        if (strcmp(s->bootId, "-") || s->repair) {
            return false;
        }
    } else if (!boot_token(text, sizeof(text), s->bootId)) {
        return false;
    }

    if (reason) {
        if (!boot_token(text, sizeof(text), s->reason)) {
            return false;
        }
    } else if (strcmp(s->reason, "-")) {
        return false;
    }

    switch (s->mode) {
    case BOOT_READY:
    case BOOT_CONFIRMED:
        return s->tries == BOOT_ATTEMPTS;
    case BOOT_NORMAL:
        return s->tries < BOOT_ATTEMPTS;
    case BOOT_REQUESTED:
    case BOOT_RECOVERY:
        return s->tries == 0;
    case BOOT_ARMED:
        return s->repair && s->tries == 1;
    case BOOT_TRIAL:
        return s->repair && s->tries == 0;
    default:
        return false;
    }
}

/* FNV-1a detects accidental damage to the serialized record. */
int record_encode(const BootState *s, char *out) {

    uint32_t hash = 2166136261U;
    int n = 0;
    int i = 0;

    if (!valid(s)) {
        return -1;
    }

    n = snprintf(out, RECORD_SIZE,
                 "UKB1 %" PRIu64 " %u %u %" PRIu64 " %s %s %s",
                 s->generation, (unsigned)s->mode, s->tries,
                 s->repair, s->bootId, s->release, s->reason);
    if (n < 0 || n + 11 > RECORD_SIZE) {
        return -1;
    }

    for (i = 0; i < n; i++) {
        hash = (hash ^ (unsigned char)out[i]) * 16777619U;
    }

    if (snprintf(out + n, RECORD_SIZE - n, " %08" PRIx32 "\n", hash) != 10) {
        return -1;
    }

    return n + 10;
}

/* Re-encode to reject invalid numbers, trailing bytes and bad checksums. */
bool record_decode(const char *buf, ssize_t length, BootState *state) {

    BootState next = {0};
    char expected[RECORD_SIZE] = {0};
    char generation[21] = {0};
    char repair[21] = {0};
    unsigned mode = 0;
    int fields = 0;
    int size = 0;

    fields = sscanf(buf, "UKB1 %20[0-9] %1u %1u %20[0-9] %64s %128s %64s",
                    generation, &mode, &next.tries, repair, next.bootId,
                    next.release, next.reason);
    if (fields != 7 || mode > BOOT_CONFIRMED) {
        return false;
    }

    errno = 0;
    next.generation = strtoull(generation, NULL, 10);
    next.repair = strtoull(repair, NULL, 10);
    if (errno) {
        return false;
    }

    next.mode = (BootMode)mode;
    size = record_encode(&next, expected);
    if (size <= 0 || size != length || memcmp(buf, expected, size)) {
        return false;
    }

    *state = next;
    return true;
}
