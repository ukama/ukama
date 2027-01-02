/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "driver.h"
#include "firmware.h"
#include "firmware_store.h"
#include "snapshot.h"
#include "tftp_server.h"
#include "utils.h"

/* One switch per daemon. opMutex serializes accepted requests, port control
 * and the poller's update steps. No socket or file is opened at boot for
 * serving firmware. Only a new, explicit apply can supply an image fd. */
static TftpServer server = {0};
static int imageFd = -1;
static uint64_t deadlineMs = 0;

bool firmware_busy(const SwitchFirmware *fw) {

    return fw->state == SWITCHD_FW_APPLYING ||
           fw->state == SWITCHD_FW_RECONNECTING ||
           fw->state == SWITCHD_FW_VERIFYING ||
           fw->state == SWITCHD_FW_UNCERTAIN;
}

void firmware_stop(void) {

    tftp_server_stop(&server);
    if (imageFd >= 0) {
        close(imageFd);
        imageFd = -1;
    }
}

static uint64_t deadline(int seconds) {

    return monotonic_msec() + (uint64_t)(seconds > 0 ? seconds : 1) * 1000;
}

static void publish(SwitchdContext *ctx, const SwitchFirmware *fw) {

    pthread_mutex_lock(&ctx->stateMutex);
    ctx->fw = *fw;
    pthread_mutex_unlock(&ctx->stateMutex);
}

static bool record(SwitchdContext *ctx, SwitchFirmware *fw,
                   SwitchdFirmwareState state, const char *detail) {

    bool saved = false;

    fw->state = state;
    fw->updatedAt = time(NULL);
    snprintf(fw->detail, sizeof(fw->detail), "%s", detail);
    saved = firmware_save(fw);
    if (!saved) {
        fw->state = SWITCHD_FW_UNCERTAIN;
        snprintf(fw->detail, sizeof(fw->detail), "cannot persist firmware state");
    }
    if (fw->state != SWITCHD_FW_APPLYING) {
        firmware_stop();
    }
    publish(ctx, fw);
    return saved;
}

void firmware_init(SwitchdContext *ctx) {

    SwitchFirmware package = {0};
    SwitchFirmware *fw = &ctx->fw;

    if (!firmware_load(fw)) {
        *fw = (SwitchFirmware){.state = SWITCHD_FW_UNCERTAIN};
        snprintf(fw->detail, sizeof(fw->detail), "invalid firmware record");
    } else if (firmware_busy(fw)) {
        /* A restart cannot distinguish a lost execute reply from a reset.
         * Only read back the outcome. Never re-arm TFTP or execute. */
        fw->state = SWITCHD_FW_RECONNECTING;
        deadlineMs = deadline(ctx->config.firmwareReconnectSec);
        snprintf(fw->detail, sizeof(fw->detail), "checking prior update");
    }
    if (firmware_manifest(ctx->config.firmwareDir, &package)) {
        snprintf(fw->available, sizeof(fw->available), "%s", package.version);
    }
}

static bool same_image(const SwitchFirmware *a, const SwitchFirmware *b) {

    return a->size == b->size && !strcmp(a->version, b->version) &&
           !strcmp(a->from, b->from) && !strcmp(a->sha256, b->sha256);
}

static bool read_info(SwitchdContext *ctx, SwitchInfo *info) {

    SwitchCapabilities caps = {0};
    int ret = SWITCHD_OK;

    pthread_mutex_lock(&ctx->driverMutex);
    ret = ctx->driver->ops.refresh_info(ctx, info, &caps);
    pthread_mutex_unlock(&ctx->driverMutex);
    return ret == SWITCHD_OK && info->serial[0] && info->softwareVersion[0];
}

int firmware_request(SwitchdContext *ctx, const char *version, int64_t requestId,
                     char *detail, size_t size) {

    SwitchFirmware fw = {0};
    const SwitchFirmware *last = &ctx->fw;
    SwitchInfo info = {0};
    const char *dir = ctx->config.firmwareDir;
    const char *error = "update in progress or unresolved";
    int ret = SWITCHD_ERR_BUSY;
    int fd = -1;

    if (pthread_mutex_trylock(&ctx->opMutex)) {
        snprintf(detail, size, "operation busy");
        return SWITCHD_ERR_BUSY;
    }
    if (firmware_busy(last) ||
        (ctx->startup.waiting && !ctx->startup.finished)) {
        goto done;
    }
    if (requestId && (requestId <= last->requestId ||
                      last->state != SWITCHD_FW_STAGED)) {
        error = "stage first and use a new request_id";
        goto done;
    }
    ret = SWITCHD_ERR_INVAL;
    if (!firmware_manifest(dir, &fw) || strcmp(version, fw.version) ||
        (requestId && !same_image(&fw, last))) {
        error = "missing, changed or invalid release manifest";
        goto done;
    }
    fd = firmware_image(dir, &fw);
    if (fd < 0) {
        error = "image missing or size or SHA-256 mismatch";
        goto done;
    }
    ret = SWITCHD_ERR_STATE;
    if (!read_info(ctx, &info) ||
        (requestId && strcmp(last->serial, info.serial))) {
        error = "switch unavailable or changed since stage";
        goto done;
    }
    snprintf(fw.serial, sizeof(fw.serial), "%s", info.serial);
    snprintf(fw.available, sizeof(fw.available), "%s", fw.version);
    fw.updatedAt = time(NULL);
    fw.requestId = last->requestId;
    if (!strcmp(info.softwareVersion, fw.version)) {
        fw.state = SWITCHD_FW_CURRENT;
        snprintf(fw.detail, sizeof(fw.detail), "already current");
        publish(ctx, &fw);
    } else if (strcmp(info.softwareVersion, fw.from)) {
        error = "installed version differs from release source";
        goto done;
    } else if (!requestId) {
        fw.state = SWITCHD_FW_STAGED;
        fw.stagedAt = fw.updatedAt;
        snprintf(fw.detail, sizeof(fw.detail), "image verified");
        publish(ctx, &fw);
    } else {
        fw.stagedAt = last->stagedAt;
        fw.requestId = requestId;
        if (!record(ctx, &fw, SWITCHD_FW_APPLYING, "queued")) {
            error = "cannot save update intent";
            goto done;
        }
        imageFd = fd;
        fd = -1;
    }
    ret = SWITCHD_OK;
done:
    if (fd >= 0) {
        close(fd);
    }
    if (ret != SWITCHD_OK) {
        snprintf(detail, size, "%s", error);
    }
    pthread_mutex_unlock(&ctx->opMutex);
    return ret;
}

/* Select the existing management route when no bind IP was supplied.
 * UDP connect chooses a local address without sending a packet. */
static bool local_address(const SwitchdConfig *cfg, char *ip, size_t size) {

    struct sockaddr_in peer = {.sin_family = AF_INET};
    struct sockaddr_in local = {0};
    socklen_t len = sizeof(local);
    int fd = -1;
    bool ok = false;

    if (strcmp(cfg->tftpBindIp, "0.0.0.0")) {
        return inet_pton(AF_INET, cfg->tftpBindIp, &local.sin_addr) == 1 &&
               inet_ntop(AF_INET, &local.sin_addr, ip, size);
    }
    peer.sin_port = htons(cfg->snmpPort);
    if (inet_pton(AF_INET, cfg->snmpHost, &peer.sin_addr) != 1) {
        return false;
    }
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        ok = connect(fd, (struct sockaddr *)&peer, sizeof(peer)) == 0 &&
             getsockname(fd, (struct sockaddr *)&local, &len) == 0 &&
             inet_ntop(AF_INET, &local.sin_addr, ip, size);
        close(fd);
    }
    return ok;
}

static void begin_transfer(SwitchdContext *ctx, SwitchFirmware *fw) {

    SwitchdConfig *cfg = &ctx->config;
    SwitchDriverOps *ops = &ctx->driver->ops;
    SwitchInfo info = {0};
    char ip[INET_ADDRSTRLEN] = {0};
    int status = 0;
    int ret = SWITCHD_OK;
    bool executed = false;

    if (!read_info(ctx, &info) || strcmp(info.serial, fw->serial) ||
        strcmp(info.softwareVersion, fw->from)) {
        record(ctx, fw, SWITCHD_FW_FAILED, "switch changed before transfer");
        return;
    }
    if (!local_address(cfg, ip, sizeof(ip))) {
        record(ctx, fw, SWITCHD_FW_FAILED, "no local TFTP address");
        return;
    }
    ret = tftp_server_start(&server, ip, cfg->tftpPort,
                            cfg->snmpHost, fw->tftpFilename, imageFd);
    if (ret != SWITCHD_OK) {
        record(ctx, fw, SWITCHD_FW_FAILED, "cannot bind TFTP or invalid peer");
        return;
    }
    pthread_mutex_lock(&ctx->driverMutex);
    ret = ops->firmware_status(ctx, &status);
    if (ret == SWITCHD_OK && status != 2 &&
        ops->firmware_prepare(ctx, ip, fw->tftpFilename) == SWITCHD_OK) {
        executed = true;
        ret = ops->firmware_execute(ctx);
    }
    pthread_mutex_unlock(&ctx->driverMutex);

    if (!executed) {
        record(ctx, fw, SWITCHD_FW_FAILED, "transfer busy or setup not verified");
        return;
    }
    /* Completion, including lost acknowledgement, is observed by GET only. */
    deadlineMs = deadline(cfg->firmwareReconnectSec);
    snprintf(fw->detail, sizeof(fw->detail), "%s", ret == SWITCHD_OK ?
             "download requested" : "execute unconfirmed, observing transfer");
    publish(ctx, fw);
}

static void poll_transfer(SwitchdContext *ctx, SwitchFirmware *fw) {

    int status = 0;
    int ret = SWITCHD_OK;
    bool sent = tftp_server_complete(&server);

    pthread_mutex_lock(&ctx->driverMutex);
    ret = ctx->driver->ops.firmware_status(ctx, &status);
    pthread_mutex_unlock(&ctx->driverMutex);

    if (ret == SWITCHD_OK) {
        fw->executeStatus = status;
        publish(ctx, fw);
    }
    if (status >= 4) {
        record(ctx, fw, SWITCHD_FW_FAILED, "switch reported transfer failure");
    } else if (sent && (status == 3 || ret != SWITCHD_OK)) {
        /* A reboot can make the final status read unavailable. */
        deadlineMs = deadline(ctx->config.firmwareReconnectSec);
        record(ctx, fw, SWITCHD_FW_RECONNECTING, "waiting for target version");
    } else if (monotonic_msec() >= deadlineMs) {
        record(ctx, fw, SWITCHD_FW_UNCERTAIN, "transfer was not confirmed");
    }
}

/* Port 1 supplies the cNode, 8 is the data uplink and 9/10 are disabled.
 * The separate DEV-03 policy owns radio startup after a cold boot. */
static bool ports_recovered(SwitchdContext *view) {

    SwitchPortState *cnode = switchd_get_port(view, 1);
    SwitchPortState *uplink = switchd_get_port(view, 8);
    SwitchPortState *sfp1 = switchd_get_port(view, 9);
    SwitchPortState *sfp2 = switchd_get_port(view, 10);
    SwitchPortState *tower = switchd_get_port(view, 3);
    SwitchPortState *amplifier = switchd_get_port(view, 4);

    return snapshot_ready(view, view->snapshot.nowMs) &&
           tower && tower->adminUp && tower->poeSupported &&
           amplifier && amplifier->adminUp && amplifier->poeSupported &&
           cnode && cnode->adminUp && cnode->linkUp &&
           cnode->poeSupported && cnode->poeEnabled && cnode->poeOperational &&
           uplink && uplink->adminUp && uplink->linkUp && uplink->poeSupported &&
           !uplink->poeEnabled && !uplink->poeOperational &&
           sfp1 && sfp2 && !sfp1->adminUp && !sfp2->adminUp;
}

static void verify_running(SwitchdContext *ctx, SwitchFirmware *fw) {

    SwitchdContext *view = NULL;
    bool target = false;
    bool recovered = false;

    if (switchd_refresh_info(ctx) == SWITCHD_OK) {
        view = snapshot_read(ctx);
        target = view && view->snapshot.info.fresh &&
                 !strcmp(view->info.serial, fw->serial) &&
                 !strcmp(view->info.softwareVersion, fw->version);
        free(view);
    }
    if (target) {
        if (fw->state == SWITCHD_FW_RECONNECTING) {
            deadlineMs = deadline(ctx->config.firmwareVerifySec);
            if (!record(ctx, fw, SWITCHD_FW_VERIFYING, "checking PoE and ports")) {
                return;
            }
        }
        if (snapshot_refresh(ctx, SWITCH_POLL_PORTS | SWITCH_POLL_KPIS) ==
            SWITCHD_OK) {
            view = snapshot_read(ctx);
            recovered = view && ports_recovered(view);
            free(view);
        }
    }
    if (recovered) {
        record(ctx, fw, SWITCHD_FW_DONE, "running version and ports verified");
    } else if (monotonic_msec() >= deadlineMs) {
        record(ctx, fw, SWITCHD_FW_UNCERTAIN, target ?
               "target running but port recovery incomplete" :
               "expected switch and target version not confirmed");
    }
}

/* Called by the existing poller. The only branch that sends commands
 * requires a live descriptor created by the current process's apply. */
bool firmware_tick(SwitchdContext *ctx) {

    SwitchFirmware fw = {0};

    if (pthread_mutex_trylock(&ctx->opMutex)) {
        return false;
    }
    fw = ctx->fw;
    if (fw.state == SWITCHD_FW_APPLYING) {
        if (imageFd >= 0 && !server.running) {
            begin_transfer(ctx, &fw);
        } else {
            poll_transfer(ctx, &fw);
        }
    } else if (fw.state == SWITCHD_FW_RECONNECTING ||
               fw.state == SWITCHD_FW_VERIFYING) {
        verify_running(ctx, &fw);
    } else {
        pthread_mutex_unlock(&ctx->opMutex);
        return false;
    }
    pthread_mutex_unlock(&ctx->opMutex);
    return true;
}
