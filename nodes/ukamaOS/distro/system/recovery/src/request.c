/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "backend.h"
#include "recovery.h"

#define REQUEST_LIMIT 8192
#define APP_LIMIT     (512ULL << 20)

/* The public key lives on B. The detached signature covers the exact file. */
static bool authorized(const void *data, size_t size, const void *signature) {

    int fd = open_file(AT_FDCWD, REC_PUBLIC_KEY);
    FILE *file = NULL;
    EVP_PKEY *key = NULL;
    EVP_MD_CTX *ctx = NULL;
    bool ok = false;

    if (fd < 0) {
        return false;
    }
    file = fdopen(fd, "r");
    if (!file) {
        close(fd);
        return false;
    }
    key = PEM_read_PUBKEY(file, NULL, NULL, NULL);
    fclose(file);
    if (!key || EVP_PKEY_base_id(key) != EVP_PKEY_ED25519) {
        EVP_PKEY_free(key);
        return false;
    }

    ctx = EVP_MD_CTX_new();
    if (ctx && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, key) == 1) {
        ok = EVP_DigestVerify(ctx, signature, 64, data, size) == 1;
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok;
}

static size_t load(int dir, const char *name, void *data, size_t limit) {

    struct stat st = {0};
    int fd = open_file(dir, name);
    size_t size = 0;

    if (fd < 0) {
        return 0;
    }
    if (!fstat(fd, &st) && st.st_size > 0 && (uint64_t)st.st_size <= limit &&
        read_bytes(fd, data, st.st_size)) {
        size = st.st_size;
    }
    close(fd);
    return size;
}

static bool token(const char *value, size_t max) {

    const char *allowed = "0123456789abcdefghijklmnopqrstuvwxyz"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ._+-";

    return value && *value && *value != '.' && *value != '-' &&
           strlen(value) <= max && strspn(value, allowed) == strlen(value);
}

static bool matches(const Repair *job, const BootState *boot) {

    char node[129] = {0};

    if (!read_line(AT_FDCWD, REC_NODE_ID_FILE, node, sizeof(node)) ||
        !*node || strcmp(node, job->node) || strcmp(boot->board, job->board)) {
        return false;
    }
    if (!token(job->release, 128) || strlen(job->sha256) != 64 ||
        strspn(job->sha256, "0123456789abcdef") != 64) {
        return false;
    }
    if (job->url && (strncmp(job->url, "https://", 8) ||
                     !job->url[8] || strlen(job->url) > 2048)) {
        return false;
    }

    if (!strcmp(job->kind, "image")) {
        return !job->app && !job->space && !job->tag;
    }

    return !strcmp(job->kind, "app") && job->size <= APP_LIMIT &&
           !strcmp(job->release, boot->release) &&
           token(job->app, 127) && token(job->space, 127) &&
           token(job->tag, 127) && strcasecmp(job->tag, "latest") &&
           strcasecmp(job->tag, "current");
}

static bool decode(json_t *object, const BootState *boot, Repair *job) {

    json_int_t id = 0;
    json_int_t bytes = 0;

    if (json_unpack(object, "{s:s,s:s,s:I,s:s,s:s,s:I,s:s,"
                    "s?:s,s?:s,s?:s,s?:s!}",
                    "board", &job->board, "nodeId", &job->node,
                    "repairId", &id, "kind", &job->kind,
                    "sha256", &job->sha256, "size", &bytes,
                    "release", &job->release, "space", &job->space,
                    "app", &job->app, "tag", &job->tag, "url", &job->url)) {
        return false;
    }

    /* Starter carries the trial ID in a signed 64-bit JSON integer. */
    if (id <= 0 || bytes <= 0) {
        return false;
    }
    job->id = id;
    job->size = bytes;
    return matches(job, boot);
}

static bool verify(const BootState *boot, Repair *job, const void *data,
                   size_t size, const unsigned char *signature) {

    if (!size || size > REQUEST_LIMIT || !authorized(data, size, signature)) {
        errno = EACCES;
        return false;
    }

    job->request = json_loadb((const char *)data, size,
                              JSON_REJECT_DUPLICATES, NULL);
    if (!job->request || !decode(job->request, boot, job)) {
        errno = EINVAL;
        return false;
    }
    if (job->id <= boot->repair) {
        errno = ESTALE;
        return false;
    }
    return true;
}

bool request_load(int dir, const BootState *boot, Repair *job) {

    unsigned char data[REQUEST_LIMIT] = {0};
    unsigned char signature[64] = {0};
    size_t size = load(dir, "request.json", data, sizeof(data));

    if (load(dir, "request.sig", signature, sizeof(signature)) !=
        sizeof(signature)) {
        errno = EACCES;
        return false;
    }
    return verify(boot, job, data, size, signature);
}

/* Keep the signed bytes intact. Serializing the decoded job changes them. */
static bool signed_job(const BootState *boot, Repair *job,
                       const char *data, const char *hex) {

    const char *digits = "0123456789abcdef";
    unsigned char signature[64] = {0};
    size_t i = 0;
    int high = 0;
    int low = 0;

    if (strlen(hex) != 128 || strspn(hex, digits) != 128) {
        return false;
    }
    for (i = 0; i < sizeof(signature); i++) {
        high = strchr(digits, hex[2 * i]) - digits;
        low = strchr(digits, hex[2 * i + 1]) - digits;
        signature[i] = (high << 4) | low;
    }
    return verify(boot, job, data, strlen(data), signature);
}

static bool download_job(int data, const BootState *boot, Repair *job) {

    char path[128] = {0};
    BackendReply reply = {0};
    Repair next = {0};
    json_t *cache = NULL;
    int status = 0;
    int n = 0;

    n = snprintf(path, sizeof(path), "/v1/repairs/next?board=%s&after=%"
                 PRIu64, boot->board, boot->repair);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }

    health_progress();
    status = backend_call(path, NULL, &reply);
    health_progress();
    if (status != 200 || !reply.size || reply.size > REQUEST_LIMIT ||
        strlen(reply.data) != reply.size ||
        !signed_job(boot, &next, reply.data, reply.signature) ||
        next.id <= job->id) {
        json_decref(next.request);
        return false;
    }

    /* Publish the body and signature together, apart from local requests. */
    cache = json_pack("{s:s,s:s}", "body", reply.data,
                      "signature", reply.signature);
    if (!cache || !write_json(data, "remote.json", cache)) {
        json_decref(cache);
        json_decref(next.request);
        return false;
    }
    json_decref(cache);
    json_decref(job->request);
    *job = next;
    job->remote = true;
    return true;
}

/* A new remote command can supersede a failed local repair. After an
 * interruption, a cached command must pass every check again.
 */
bool request_remote(int data, const BootState *boot, bool poll, Repair *job) {

    json_t *cache = read_json(data, "remote.json", 2 * REQUEST_LIMIT + 256);
    Repair saved = {0};
    const char *body = NULL;
    const char *signature = NULL;

    if (cache && !json_unpack(cache, "{s:s,s:s!}", "body", &body,
                              "signature", &signature) &&
        signed_job(boot, &saved, body, signature) && saved.id > job->id) {
        json_decref(job->request);
        *job = saved;
        job->remote = true;
    } else {
        json_decref(saved.request);
    }
    json_decref(cache);
    if (poll) {
        download_job(data, boot, job);
    }
    return job->remote;
}
