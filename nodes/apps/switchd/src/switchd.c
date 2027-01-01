/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "alarms.h"
#include "config.h"
#include "driver.h"
#include "policy.h"
#include "switchd.h"
#include "snapshot.h"
#include "jserdes.h"
#include "tftp_server.h"
#include "utils.h"

#include "usys_log.h"

SwitchdContext gSwitchd;
static TftpServer gTftp;

static void op_reset(SwitchOperation *op) {
    memset(op, 0, sizeof(*op));
    op->state = SWITCHD_OP_STATE_IDLE;
}

static int op_begin(SwitchdContext *ctx,
                    SwitchdOperationType type,
                    uint32_t portId,
                    const char *detail) {
    if (pthread_mutex_trylock(&ctx->opMutex) != 0) {
        return SWITCHD_ERR_BUSY;
    }

    pthread_mutex_lock(&ctx->stateMutex);
    if (type == SWITCHD_OP_FW_APPLY && ctx->fw.state != SWITCHD_FW_STAGED) {
        pthread_mutex_unlock(&ctx->stateMutex);
        pthread_mutex_unlock(&ctx->opMutex);
        return SWITCHD_ERR_STATE;
    }
    ctx->op.id = ++ctx->nextOpId;
    ctx->op.type = type;
    ctx->op.state = SWITCHD_OP_STATE_RUNNING;
    ctx->op.portId = portId;
    ctx->op.progress = 0;
    ctx->op.error = SWITCHD_OK;
    ctx->op.startedAt = time(NULL);
    ctx->op.endedAt = 0;
    snprintf(ctx->op.detail,
             sizeof(ctx->op.detail),
             "%s",
             detail ? detail : "");
    ctx->state = (type == SWITCHD_OP_FW_APPLY) ?
                 SWITCHD_STATE_UPDATING : SWITCHD_STATE_BUSY;
    pthread_mutex_unlock(&ctx->stateMutex);
    return SWITCHD_OK;
}

static void op_end(SwitchdContext *ctx, int error, const char *detail) {
    pthread_mutex_lock(&ctx->stateMutex);
    ctx->op.state = (error == SWITCHD_OK) ?
                    SWITCHD_OP_STATE_DONE : SWITCHD_OP_STATE_FAILED;
    ctx->op.error = error;
    ctx->op.progress = (error == SWITCHD_OK) ? 100 : ctx->op.progress;
    ctx->op.endedAt = time(NULL);
    if (detail != NULL) {
        snprintf(ctx->op.detail, sizeof(ctx->op.detail), "%s", detail);
    }
    if (!ctx->terminate) {
        ctx->state = snapshot_ready(ctx, monotonic_msec()) ?
                     SWITCHD_STATE_READY : SWITCHD_STATE_DEGRADED;
    }
    pthread_mutex_unlock(&ctx->stateMutex);
    pthread_mutex_unlock(&ctx->opMutex);
}

static void set_stage(SwitchdContext *ctx, const char *name) {

    snprintf(ctx->snapshot.stage, sizeof(ctx->snapshot.stage), "%s", name);
}

static bool stopping(SwitchdContext *ctx) {

    bool stop = false;

    pthread_mutex_lock(&ctx->stateMutex);
    stop = ctx->terminate;
    pthread_mutex_unlock(&ctx->stateMutex);
    return stop;
}

static bool poll_due(uint64_t nowMs, uint64_t lastMs, int seconds) {

    uint64_t interval = (uint64_t)(seconds > 0 ? seconds : 1) * 1000ULL;

    return nowMs < lastMs || nowMs - lastMs >= interval;
}

static void *poller_main(void *arg) {

    SwitchdContext *ctx = arg;
    uint64_t nowMs = monotonic_msec();
    uint64_t lastInfo = nowMs;
    uint64_t lastKpis = nowMs;
    uint64_t lastPorts = nowMs;
    unsigned int groups = 0;
    int ret = SWITCHD_OK;

    pthread_mutex_lock(&ctx->stateMutex);
    ctx->snapshot.pollerStartedAt = time(NULL);
    set_stage(ctx, "poller");
    /* A failed probe must not delay discovery until the info interval. */
    groups = ctx->snapshot.seq ? 0 : SWITCH_POLL_ALL;
    pthread_mutex_unlock(&ctx->stateMutex);

    while (!stopping(ctx)) {
        nowMs = monotonic_msec();
        if (poll_due(nowMs, lastKpis, ctx->config.pollKpisSec)) {
            groups |= SWITCH_POLL_KPIS;
        }
        if (poll_due(nowMs, lastInfo, ctx->config.pollInfoSec)) {
            groups |= SWITCH_POLL_INFO;
        }
        if (poll_due(nowMs, lastPorts, ctx->config.pollStatusSec)) {
            groups |= SWITCH_POLL_PORTS;
        }

        if (groups) {
            pthread_mutex_lock(&ctx->stateMutex);
            ctx->snapshot.pollerLoops++;
            ctx->snapshot.lastPollerAt = time(NULL);
            pthread_mutex_unlock(&ctx->stateMutex);

            ret = snapshot_refresh(ctx, groups);
            if (ret != SWITCHD_OK) {
                usys_log_error("switchd: poll mask=%u failed ret=%d",
                               groups, ret);
            }
            if (groups & SWITCH_POLL_INFO) {
                lastInfo = nowMs;
            }
            if (groups & SWITCH_POLL_KPIS) {
                lastKpis = nowMs;
            }
            if (groups & SWITCH_POLL_PORTS) {
                lastPorts = nowMs;
            }
            groups = 0;
        }
        sleep(1);
    }

    pthread_mutex_lock(&ctx->stateMutex);
    set_stage(ctx, "poller-exit");
    pthread_mutex_unlock(&ctx->stateMutex);
    return NULL;
}

static void *alarm_main(void *arg) {

    SwitchdContext *ctx = arg;
    int remaining = 0;

    while (!stopping(ctx)) {
        if (remaining <= 0) {
            (void)alarms_scan(ctx);
            remaining = ctx->config.alarmScanSec;
        }
        sleep(1);
        remaining--;
    }

    return NULL;
}

int switchd_init(SwitchdContext *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    pthread_mutex_init(&ctx->stateMutex, NULL);
    pthread_mutex_init(&ctx->opMutex, NULL);
    pthread_mutex_init(&ctx->alarmMutex, NULL);
    pthread_mutex_init(&ctx->driverMutex, NULL);
    pthread_mutex_init(&ctx->policyMutex, NULL);

    ctx->state = SWITCHD_STATE_INIT;
    op_reset(&ctx->op);
    ctx->fw.state = SWITCHD_FW_IDLE;

    if (config_load(&ctx->config) != SWITCHD_OK) {
        return SWITCHD_ERR_INTERNAL;
    }
    if (mkdir_p(ctx->config.tftpRoot, 0755) != 0) {
        return SWITCHD_ERR_IO;
    }
    (void)policy_load(ctx);

    if (driver_init(ctx) != SWITCHD_OK) {
        return SWITCHD_ERR_INTERNAL;
    }

    snapshot_init(ctx);
    set_stage(ctx, "probe");
    ctx->snapshot.probeResult = ctx->driver->ops.probe(ctx);
    if (ctx->snapshot.probeResult != SWITCHD_OK) {
        usys_log_error("switchd: probe failed: %d", ctx->snapshot.probeResult);
        ctx->state = SWITCHD_STATE_DEGRADED;
    } else {
        set_stage(ctx, "initial-poll");
        (void)snapshot_refresh(ctx, SWITCH_POLL_ALL);
    }

    set_stage(ctx, "ready");
    return SWITCHD_OK;
}

int switchd_start(SwitchdContext *ctx) {
    if (pthread_create(&ctx->pollerThread, NULL, poller_main, ctx) != 0) {
        return SWITCHD_ERR_INTERNAL;
    }
    pthread_mutex_lock(&ctx->stateMutex);
    ctx->pollerRunning = true;
    pthread_mutex_unlock(&ctx->stateMutex);

    if (pthread_create(&ctx->alarmThread, NULL, alarm_main, ctx) != 0) {
        switchd_request_terminate(ctx);
        pthread_join(ctx->pollerThread, NULL);
        return SWITCHD_ERR_INTERNAL;
    }
    ctx->alarmRunning = true;

    return SWITCHD_OK;
}

void switchd_request_terminate(SwitchdContext *ctx) {
    if (ctx != NULL) {
        pthread_mutex_lock(&ctx->stateMutex);
        ctx->terminate = true;
        ctx->state = SWITCHD_STATE_TERMINATING;
        pthread_mutex_unlock(&ctx->stateMutex);
    }
}

void switchd_stop(SwitchdContext *ctx) {
    switchd_request_terminate(ctx);

    if (ctx->pollerRunning) {
        pthread_join(ctx->pollerThread, NULL);
    }
    if (ctx->alarmRunning) {
        pthread_join(ctx->alarmThread, NULL);
    }

    tftp_server_stop(&gTftp);
}

void switchd_cleanup(SwitchdContext *ctx) {
    driver_cleanup(ctx);
    pthread_mutex_destroy(&ctx->stateMutex);
    pthread_mutex_destroy(&ctx->opMutex);
    pthread_mutex_destroy(&ctx->alarmMutex);
    pthread_mutex_destroy(&ctx->driverMutex);
    pthread_mutex_destroy(&ctx->policyMutex);
}

int switchd_refresh_info(SwitchdContext *ctx) {

    return snapshot_refresh(ctx, SWITCH_POLL_INFO);
}

int switchd_refresh_ports(SwitchdContext *ctx) {

    return snapshot_refresh(ctx, SWITCH_POLL_PORTS);
}

int switchd_refresh_kpis(SwitchdContext *ctx) {

    return snapshot_refresh(ctx, SWITCH_POLL_KPIS);
}

JsonObj *switchd_debug_status_json(const SwitchdContext *ctx) {
    JsonObj *root = NULL;
    JsonObj *polls = NULL;
    JsonObj *last = NULL;
    JsonObj *cfg = NULL;
    JsonObj *cache = NULL;
    const SwitchSnapshot *meta = NULL;

    root = json_object();
    polls = json_object();
    last = json_object();
    cfg = json_object();


    if (ctx == NULL) {
        return root;
    }

    meta = &ctx->snapshot;
    cache = json_serialize_switch_kpis(ctx);
    json_object_set_new(root, "seq", json_integer((json_int_t)meta->seq));
    json_object_set_new(root, "state", json_string(state_to_str(ctx->state)));
    json_object_set_new(root, "stage", json_string(meta->stage));
    json_object_set_new(root, "reachable", json_boolean(ctx->info.reachable));
    json_object_set_new(root, "driver",
                        json_string(ctx->driver ? ctx->driver->name : ""));
    json_object_set_new(root, "pollerRunning",
                        json_boolean(ctx->pollerRunning));
    json_object_set_new(root, "pollerLoops",
                        json_integer((json_int_t)meta->pollerLoops));

    json_object_set_new(cfg, "snmpHost", json_string(ctx->config.snmpHost));
    json_object_set_new(cfg, "snmpPort", json_integer(ctx->config.snmpPort));
    json_object_set_new(cfg, "snmpTimeoutMs",
                        json_integer(ctx->config.snmpTimeoutMs));
    json_object_set_new(cfg, "snmpRetries",
                        json_integer(ctx->config.snmpRetries));
    json_object_set_new(cfg, "pollKpisSec",
                        json_integer(ctx->config.pollKpisSec));
    json_object_set_new(cfg, "pollInfoSec",
                        json_integer(ctx->config.pollInfoSec));
    json_object_set_new(cfg, "pollStatusSec",
                        json_integer(ctx->config.pollStatusSec));
    json_object_set_new(root, "config", cfg);

    json_object_set_new(polls, "kpiAttempts",
                        json_integer((json_int_t)meta->kpis.attempts));
    json_object_set_new(polls, "kpiSuccess",
                        json_integer((json_int_t)meta->kpis.successes));
    json_object_set_new(polls, "kpiFailure",
                        json_integer((json_int_t)meta->kpis.attempts - meta->kpis.successes));
    json_object_set_new(polls, "infoAttempts",
                        json_integer((json_int_t)meta->info.attempts));
    json_object_set_new(polls, "infoSuccess",
                        json_integer((json_int_t)meta->info.successes));
    json_object_set_new(polls, "infoFailure",
                        json_integer((json_int_t)meta->info.attempts - meta->info.successes));
    json_object_set_new(polls, "portAttempts",
                        json_integer((json_int_t)meta->ports.attempts));
    json_object_set_new(polls, "portSuccess",
                        json_integer((json_int_t)meta->ports.successes));
    json_object_set_new(polls, "portFailure",
                        json_integer((json_int_t)meta->ports.attempts - meta->ports.successes));
    json_object_set_new(root, "polls", polls);

    json_object_set_new(last, "probeRet", json_integer(meta->probeResult));
    json_object_set_new(last, "kpisRet", json_integer(meta->kpis.result));
    json_object_set_new(last, "infoRet", json_integer(meta->info.result));
    json_object_set_new(last, "portsRet", json_integer(meta->ports.result));
    json_object_set_new(last, "pollerStartedAt",
                        json_integer((json_int_t)meta->pollerStartedAt));
    json_object_set_new(last, "lastPollerAt",
                        json_integer((json_int_t)meta->lastPollerAt));
    json_object_set_new(last, "lastKpisAttemptAt",
                        json_integer((json_int_t)meta->kpis.attemptedMs / 1000));
    json_object_set_new(last, "lastKpisSuccessAt",
                        json_integer((json_int_t)meta->kpis.observedMs / 1000));
    json_object_set_new(last, "lastInfoAttemptAt",
                        json_integer((json_int_t)meta->info.attemptedMs / 1000));
    json_object_set_new(last, "lastInfoSuccessAt",
                        json_integer((json_int_t)meta->info.observedMs / 1000));
    json_object_set_new(last, "lastPortsAttemptAt",
                        json_integer((json_int_t)meta->ports.attemptedMs / 1000));
    json_object_set_new(last, "lastPortsSuccessAt",
                        json_integer((json_int_t)meta->ports.observedMs / 1000));
    json_object_set_new(root, "last", last);

    json_object_set_new(cache, "kpisUpdatedAt",
                        json_integer((json_int_t)ctx->kpis.updatedAt));
    json_object_set_new(cache, "infoUpdatedAt",
                        json_integer((json_int_t)ctx->info.updatedAt));
    json_object_set_new(cache, "portCount", json_integer(ctx->portCount));
    json_object_set_new(root, "cache", cache);
    json_object_set_new(root, "policy", policy_serialize(ctx));

    return root;
}

SwitchPortState *switchd_get_port(SwitchdContext *ctx, uint32_t portId) {
    uint32_t i;

    for (i = 0; i < ctx->portCount && i < SWITCHD_MAX_PORTS; i++) {
        if (ctx->ports[i].id == portId) {
            return &ctx->ports[i];
        }
    }

    return NULL;
}

static int check_port(SwitchdContext *ctx, uint32_t portId, bool requirePoe) {

    SwitchdContext *view = snapshot_read(ctx);
    SwitchPortState *port = NULL;
    uint32_t field = requirePoe ? SWITCH_PORT_POE_SUPPORT : SWITCH_PORT_ADMIN;
    int ret = SWITCHD_OK;

    if (!view) {
        return SWITCHD_ERR_NOMEM;
    }
    port = switchd_get_port(view, portId);
    if (!view->snapshot.ports.fresh) {
        ret = SWITCHD_ERR_STATE;
    } else if (!port) {
        ret = SWITCHD_ERR_NOTFOUND;
    } else if (!port->present || !(port->quality.valid & field)) {
        ret = SWITCHD_ERR_STATE;
    } else if (requirePoe && !port->poeSupported) {
        ret = SWITCHD_ERR_UNSUPPORTED;
    }
    free(view);
    return ret;
}

int switchd_set_port_admin(SwitchdContext *ctx, uint32_t portId, bool up) {
    int ret = check_port(ctx, portId, false);

    if (ret != SWITCHD_OK) {
        return ret;
    }

    ret = op_begin(ctx,
                   SWITCHD_OP_PORT_ADMIN_SET,
                   portId,
                   up ? "admin up" : "admin down");
    if (ret != SWITCHD_OK) {
        return ret;
    }

    pthread_mutex_lock(&ctx->driverMutex);
    ret = ctx->driver->ops.set_port_admin(ctx, portId, up);
    if (ret == SWITCHD_OK && ctx->config.saveAfterWrite &&
        ctx->driver->ops.save_config) {
        (void)ctx->driver->ops.save_config(ctx);
    }
    pthread_mutex_unlock(&ctx->driverMutex);

    if (ret == SWITCHD_OK) {
        (void)switchd_refresh_ports(ctx);
    }
    op_end(ctx, ret, (ret == SWITCHD_OK) ? "ok" : "set admin failed");
    return ret;
}

int switchd_set_port_poe(SwitchdContext *ctx, uint32_t portId, bool on) {
    int ret = check_port(ctx, portId, true);

    if (ret != SWITCHD_OK) {
        return ret;
    }

    ret = op_begin(ctx,
                   SWITCHD_OP_PORT_POE_SET,
                   portId,
                   on ? "poe on" : "poe off");
    if (ret != SWITCHD_OK) {
        return ret;
    }

    pthread_mutex_lock(&ctx->driverMutex);
    ret = ctx->driver->ops.set_port_poe(ctx, portId, on);
    if (ret == SWITCHD_OK && ctx->config.saveAfterWrite &&
        ctx->driver->ops.save_config) {
        (void)ctx->driver->ops.save_config(ctx);
    }
    pthread_mutex_unlock(&ctx->driverMutex);

    if (ret == SWITCHD_OK) {
        (void)switchd_refresh_ports(ctx);
    }
    op_end(ctx, ret, (ret == SWITCHD_OK) ? "ok" : "set poe failed");
    return ret;
}

int switchd_cycle_port_poe(SwitchdContext *ctx, uint32_t portId, int offMs) {
    struct timespec ts = {0};
    int ret = check_port(ctx, portId, true);

    if (ret != SWITCHD_OK) {
        return ret;
    }

    ret = op_begin(ctx, SWITCHD_OP_PORT_POE_CYCLE, portId, "poe cycle");
    if (ret != SWITCHD_OK) {
        return ret;
    }

    pthread_mutex_lock(&ctx->driverMutex);
    ret = ctx->driver->ops.set_port_poe(ctx, portId, false);
    pthread_mutex_unlock(&ctx->driverMutex);

    if (ret == SWITCHD_OK) {
        ts.tv_sec = offMs / 1000;
        ts.tv_nsec = (long)(offMs % 1000) * 1000000L;
        nanosleep(&ts, NULL);

        pthread_mutex_lock(&ctx->driverMutex);
        ret = ctx->driver->ops.set_port_poe(ctx, portId, true);
        if (ret == SWITCHD_OK && ctx->config.saveAfterWrite &&
            ctx->driver->ops.save_config) {
            (void)ctx->driver->ops.save_config(ctx);
        }
        pthread_mutex_unlock(&ctx->driverMutex);
    }

    if (ret == SWITCHD_OK) {
        (void)switchd_refresh_ports(ctx);
    }
    op_end(ctx, ret, (ret == SWITCHD_OK) ? "ok" : "poe cycle failed");
    return ret;
}

int switchd_stage_firmware(SwitchdContext *ctx,
                           const char *path,
                           const char *version,
                           const char *sha256) {
    char dst[512];
    const char *base;
    struct stat st;
    int ret;
    size_t len;

    ret = op_begin(ctx, SWITCHD_OP_FW_STAGE, 0, "firmware stage");
    if (ret != SWITCHD_OK) {
        return ret;
    }

    if (path == NULL || access(path, R_OK) != 0) {
        op_end(ctx, SWITCHD_ERR_NOTFOUND, "firmware file not readable");
        return SWITCHD_ERR_NOTFOUND;
    }

    base = strrchr(path, '/');
    base = (base == NULL) ? path : base + 1;

    snprintf(dst, sizeof(dst), "%s/%s", ctx->config.tftpRoot, base);
    if (copy_file(path, dst) != 0 || stat(dst, &st) != 0) {
        op_end(ctx, SWITCHD_ERR_IO, "failed to stage firmware");
        return SWITCHD_ERR_IO;
    }

    pthread_mutex_lock(&ctx->stateMutex);
    memset(&ctx->fw, 0, sizeof(ctx->fw));

    len = strlen(dst);
    if (len >= sizeof(ctx->fw.path)) {
        len = sizeof(ctx->fw.path) - 1;
    }
    memcpy(ctx->fw.path, dst, len);
    ctx->fw.path[len] = '\0';

    len = strlen(base);
    if (len >= sizeof(ctx->fw.tftpFilename)) {
        len = sizeof(ctx->fw.tftpFilename) - 1;
    }
    memcpy(ctx->fw.tftpFilename, base, len);
    ctx->fw.tftpFilename[len] = '\0';

    if (version != NULL) {
        snprintf(ctx->fw.version, sizeof(ctx->fw.version), "%s", version);
    }
    if (sha256 != NULL) {
        snprintf(ctx->fw.sha256, sizeof(ctx->fw.sha256), "%s", sha256);
    }

    ctx->fw.size = st.st_size;
    ctx->fw.state = SWITCHD_FW_STAGED;
    ctx->fw.executeStatus = 1;
    ctx->fw.stagedAt = time(NULL);
    ctx->fw.updatedAt = time(NULL);

    pthread_mutex_unlock(&ctx->stateMutex);
    op_end(ctx, SWITCHD_OK, "staged");
    return SWITCHD_OK;
}

int switchd_apply_firmware(SwitchdContext *ctx) {
    time_t deadline = 0;
    int ret = SWITCHD_OK;

    ret = op_begin(ctx, SWITCHD_OP_FW_APPLY, 0, "firmware apply");
    if (ret != SWITCHD_OK) {
        return ret;
    }

    pthread_mutex_lock(&ctx->stateMutex);
    ctx->fw.state = SWITCHD_FW_APPLYING;
    ctx->fw.updatedAt = time(NULL);

    pthread_mutex_unlock(&ctx->stateMutex);
    ret = tftp_server_start(&gTftp,
                            ctx->config.tftpBindIp,
                            ctx->config.tftpPort,
                            ctx->config.tftpRoot,
                            ctx->fw.tftpFilename);
    if (ret != SWITCHD_OK) {
        pthread_mutex_lock(&ctx->stateMutex);
        ctx->fw.state = SWITCHD_FW_FAILED;
        snprintf(ctx->fw.detail,
                 sizeof(ctx->fw.detail),
                 "failed to start TFTP server");
        pthread_mutex_unlock(&ctx->stateMutex);
        op_end(ctx, ret, ctx->fw.detail);
        return ret;
    }

    pthread_mutex_lock(&ctx->driverMutex);
    ret = ctx->driver->ops.firmware_apply(ctx, &ctx->fw);
    pthread_mutex_unlock(&ctx->driverMutex);
    tftp_server_stop(&gTftp);

    if (ret != SWITCHD_OK) {
        pthread_mutex_lock(&ctx->stateMutex);
        ctx->fw.state = SWITCHD_FW_FAILED;
        snprintf(ctx->fw.detail,
                 sizeof(ctx->fw.detail),
                 "switch reported firmware transfer failure");
        pthread_mutex_unlock(&ctx->stateMutex);
        op_end(ctx, ret, ctx->fw.detail);
        return ret;
    }

    pthread_mutex_lock(&ctx->stateMutex);
    ctx->fw.state = SWITCHD_FW_RECONNECTING;
    ctx->state = SWITCHD_STATE_RECOVERING;
    pthread_mutex_unlock(&ctx->stateMutex);

    deadline = time(NULL) + ctx->config.firmwareReconnectSec;
    while (time(NULL) < deadline) {
        sleep(2);
        if (switchd_refresh_info(ctx) == SWITCHD_OK) {
            break;
        }
    }

    pthread_mutex_lock(&ctx->stateMutex);
    ctx->fw.state = SWITCHD_FW_VERIFYING;
    pthread_mutex_unlock(&ctx->stateMutex);
    if (switchd_refresh_info(ctx) != SWITCHD_OK ||
        switchd_refresh_ports(ctx) != SWITCHD_OK ||
        switchd_refresh_kpis(ctx) != SWITCHD_OK) {
        pthread_mutex_lock(&ctx->stateMutex);
        ctx->fw.state = SWITCHD_FW_FAILED;
        snprintf(ctx->fw.detail,
                 sizeof(ctx->fw.detail),
                 "switch did not recover after update");
        pthread_mutex_unlock(&ctx->stateMutex);
        op_end(ctx, SWITCHD_ERR_TIMEOUT, ctx->fw.detail);
        return SWITCHD_ERR_TIMEOUT;
    }

    pthread_mutex_lock(&ctx->stateMutex);
    ctx->fw.state = SWITCHD_FW_DONE;
    ctx->fw.executeStatus = 3;
    snprintf(ctx->fw.detail,
             sizeof(ctx->fw.detail),
             "firmware apply complete");
    pthread_mutex_unlock(&ctx->stateMutex);
    op_end(ctx, SWITCHD_OK, ctx->fw.detail);
    return SWITCHD_OK;
}
