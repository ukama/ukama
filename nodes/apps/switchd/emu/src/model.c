/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "model.h"

typedef struct {
    const char *name;
    int loadMw;
    int poeClass;
} PortProfile;

/* Whole watts keep the summed output equal to the Integer32 aggregate. */
static const PortProfile profile[EMU_MAX_PORTS] = {
    {"cnode-poe",   6000, 3},
    {"spare-poe",      0, 0},
    {"tnode-poe",  12000, 4},
    {"anode-poe",   8000, 4},
    {"external-5",     0, 0},
    {"external-6",     0, 0},
    {"external-7",     0, 0},
    {"uplink",         0, 0},
    {"sfp-9",          0, 0},
    {"sfp-10",         0, 0}
};

static int current_ma(int powerMw, int voltageMv) {

    if (voltageMv <= 0) {
        return 0;
    }

    return (int)(((int64_t)powerMw * 1000 + voltageMv / 2) / voltageMv);
}

static void model_update_port_counters(EmuPortState *port) {

    uint64_t base = 0;

    if (!port || !port->present || !port->linkUp) {
        return;
    }

    base = (uint64_t)port->id;

    port->rxBytes += 4096U + (base * 257U);
    port->txBytes += 3072U + (base * 193U);
    port->rxPackets += 32U + base;
    port->txPackets += 24U + base;

    if (port->faultLink) {
        port->rxErrors += 1U;
        port->txErrors += 1U;
    }

    if (port->faultPoe) {
        port->txErrors += 1U;
    }
}

void model_recompute(EmuModel *model) {

    EmuPortState *port = NULL;
    size_t i = 0;
    int poeUsed = 0;
    int poeAlarm = 0;
    int linkAlarm = 0;
    int empty = 0;

    for (i = 0; i < model->portCount; i++) {
        port = &model->ports[i];
        empty = model->faults.emptyPortId == (int)port->id;
        port->poeOperStatus = port->poeSupported && port->poeAdminEnabled &&
                              !port->faultPoe && !empty && profile[i].loadMw > 0;
        port->poePowerMw = port->poeOperStatus ? profile[i].loadMw : 0;
        port->poeVoltageMv = port->poeOperStatus ? 52000 : 0;
        port->poeCurrentMa = current_ma(port->poePowerMw, port->poeVoltageMv);
        poeUsed += port->poePowerMw;

        if (!port->adminUp || port->faultLink) {
            port->linkUp = 0;
        } else if (profile[i].loadMw > 0) {
            port->linkUp = port->poeOperStatus;
        } else if (port->id == 8) {
            port->linkUp = 1;
        }
        port->speedMbps = port->linkUp ? 1000U : 0U;

        model_update_port_counters(port);
        if (port->faultPoe) {
            poeAlarm = 1;
        }
        if (port->faultLink) {
            linkAlarm = 1;
        }

        port->updatedAt = time(NULL);
    }

    model->info.poeUsedMw = poeUsed;
    model->info.alarmPoeFailure =
        poeAlarm || (poeUsed > model->info.poeBudgetMw);
    model->info.alarmLinkFailure = linkAlarm;
    model->info.systemPowerMw = 25000 + poeUsed;
    model->info.systemCurrentMa = current_ma(model->info.systemPowerMw,
                                             model->info.inputVoltageMv);
    model->info.updatedAt = time(NULL);
}

static void model_init_default_port(EmuPortState *port, uint32_t id) {

    const PortProfile *config = &profile[id - 1];

    memset(port, 0, sizeof(*port));
    port->id = id;
    snprintf(port->name, sizeof(port->name), "%s", config->name);
    snprintf(port->media, sizeof(port->media), "%s",
             id <= 8 ? "copper" : "sfp");

    /* Only cNode has power before switch.d applies the site policy. */
    port->present = 1;
    port->adminUp = id <= 8;
    port->fullDuplex = 1;
    port->poeSupported = id <= 8;
    port->poeAdminEnabled = id == 1;
    port->poeClassId = config->poeClass;
    port->updatedAt = time(NULL);
}

static uint64_t monotonic_ticks(void) {

    struct timespec now = {0};

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return 0;
    }

    return (uint64_t)now.tv_sec * 100 + now.tv_nsec / 10000000;
}

uint32_t model_uptime_ticks(const EmuModel *model) {

    return model->initialTicks +
           (uint32_t)(monotonic_ticks() - model->startedTicks);
}

void model_cold_start(EmuModel *model) {

    size_t i = 0;

    model->startedTicks = monotonic_ticks();
    model->initialTicks = 0;
    for (i = 0; i < model->portCount; i++) {
        model_init_default_port(&model->ports[i], (uint32_t)(i + 1));
    }
    model_recompute(model);
}

void model_init(EmuModel *model, const EmuConfig *cfg) {

    const char *serial = getenv("SWITCHEMU_SERIAL");
    const char *uptime = getenv("SWITCHEMU_UPTIME_SEC");
    const char *target = getenv("SWITCHEMU_TARGET_VERSION");
    unsigned long seconds = 0;
    char *end = NULL;

    memset(model, 0, sizeof(*model));
    pthread_mutex_init(&model->lock, NULL);

    model->cfg = *cfg;
    model->portCount = EMU_MAX_PORTS;
    model->running = 1;
    model->httpFd = -1;
    model->snmpFd = -1;
    model->tftpFd = -1;

    snprintf(model->activeScenario,
             sizeof(model->activeScenario),
             "%s",
             cfg->scenario);
    snprintf(model->info.manufacturer,
             sizeof(model->info.manufacturer),
             "Tycon Systems");
    snprintf(model->info.serial,
             sizeof(model->info.serial),
             "%s", serial && *serial ? serial : "EMU-TYCON-0001");
    snprintf(model->info.hardwareVersion,
             sizeof(model->info.hardwareVersion),
             "HW-EMU-1.0");
    snprintf(model->info.softwareVersion,
             sizeof(model->info.softwareVersion),
             "SW-EMU-1.0.0");

    model->info.reachable = 1;
    model->info.systemTempC = 40;
    model->info.ambientTempC = 33;
    model->info.inputVoltageMv = 54000;
    model->info.poeBudgetMw = 240000;

    if (!target || !*target) {
        target = "SW-EMU-1.1.0";
    }
    if (strlen(target) < sizeof(model->firmware.stagedVersion) &&
        strspn(target, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                        "abcdefghijklmnopqrstuvwxyz.-_+") == strlen(target)) {
        strcpy(model->firmware.stagedVersion, target);
    }
    model->firmware.executeStatus = 1;
    model->firmware.rebootDelaySec = 2;
    model->firmware.applyDelaySec = 3;
    model->firmware.state = FW_IDLE;
    model->firmware.stateSince = time(NULL);

    model_cold_start(model);
    if (uptime && *uptime) {
        seconds = strtoul(uptime, &end, 10);
        if (!*end && seconds <= UINT32_MAX / 100) {
            model->initialTicks = (uint32_t)seconds * 100;
        }
    }
}

void model_set_reachable(EmuModel *model, int reachable) {

    model->info.reachable = reachable ? 1 : 0;
}

int model_set_port_link(EmuModel *model, unsigned int portId, int up) {

    if (portId < 1 || portId > model->portCount) {
        return STATUS_NOK;
    }

    model->ports[portId - 1].faultLink = up ? 0 : 1;
    model->ports[portId - 1].linkUp = up ? 1 : 0;
    model->ports[portId - 1].speedMbps = up ? 1000U : 0U;
    model->ports[portId - 1].updatedAt = time(NULL);

    model_recompute(model);

    return STATUS_OK;
}

int model_set_port_admin(EmuModel *model, unsigned int portId, int up) {

    if (portId < 1 || portId > model->portCount) {
        return STATUS_NOK;
    }

    model->ports[portId - 1].adminUp = up ? 1 : 0;
    model->ports[portId - 1].updatedAt = time(NULL);

    if (!up) {
        model->ports[portId - 1].linkUp = 0;
        model->ports[portId - 1].speedMbps = 0;
    }

    model_recompute(model);

    return STATUS_OK;
}

int model_set_port_poe(EmuModel *model, unsigned int portId, int on) {

    if (portId < 1 || portId > model->portCount ||
        !model->ports[portId - 1].poeSupported) {
        return STATUS_NOK;
    }

    model->ports[portId - 1].poeAdminEnabled = on ? 1 : 0;
    model->ports[portId - 1].updatedAt = time(NULL);

    model_recompute(model);

    return STATUS_OK;
}

void model_stage_firmware(EmuModel *model,
                          const char *path,
                          const char *filename) {

    /* The old text upload fixture cannot interrupt a Tycon download. */
    if (model->firmware.state == FW_PULLING ||
        model->firmware.state == FW_APPLYING ||
        model->firmware.state == FW_REBOOTING) {
        return;
    }
    snprintf(model->firmware.stagedPath,
             sizeof(model->firmware.stagedPath),
             "%s",
             (path != NULL) ? path : "");
    snprintf(model->firmware.stagedFilename,
             sizeof(model->firmware.stagedFilename),
             "%s",
             (filename != NULL) ? filename : "");

    model->firmware.state = FW_STAGED;
    model->firmware.stateSince = time(NULL);
}
