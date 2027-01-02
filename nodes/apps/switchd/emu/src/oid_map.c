/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "model.h"
#include "oid_map.h"

#define OID_SERIAL       "1.3.6.1.4.1.12284.5.1.7.0"
#define OID_MANUFACTURER "1.3.6.1.4.1.12284.5.1.8.0"
#define OID_HWVER        "1.3.6.1.4.1.12284.5.1.9.0"
#define OID_SWVER        "1.3.6.1.4.1.12284.5.1.10.0"
#define OID_LOAD_ADDRESS "1.3.6.1.4.1.12284.5.1.11.0"
#define OID_LOAD_FILE    "1.3.6.1.4.1.12284.5.1.12.0"
#define OID_LOAD_TYPE    "1.3.6.1.4.1.12284.5.1.13.0"
#define OID_EXEC_STATUS  "1.3.6.1.4.1.12284.5.1.15.0"
#define OID_POE_USED     "1.3.6.1.4.1.12284.5.2.2.0"
#define OID_POE_BUDGET   "1.3.6.1.4.1.12284.5.2.3.0"
#define OID_SYS_TEMP     "1.3.6.1.4.1.12284.5.6.3.0"
#define OID_AMB_TEMP     "1.3.6.1.4.1.12284.5.6.6.0"
#define OID_IN_VOLT      "1.3.6.1.4.1.12284.5.6.13.0"
#define OID_SYS_CURR     "1.3.6.1.4.1.12284.5.6.14.0"
#define OID_SYS_POWER    "1.3.6.1.4.1.12284.5.6.17.0"
#define OID_ALARM_LINK   "1.3.6.1.4.1.12284.5.6.28.0"
#define OID_ALARM_POE    "1.3.6.1.4.1.12284.5.6.29.0"

/* Standard IF-MIB OID prefixes */
#define OID_UPTIME             "1.3.6.1.2.1.1.3.0"
#define OID_IF_NUMBER          "1.3.6.1.2.1.2.1.0"
#define OID_IF_DESCR_PFX       "1.3.6.1.2.1.2.2.1.2."
#define OID_IF_SPEED_PFX       "1.3.6.1.2.1.2.2.1.5."
#define OID_IF_ADMIN_PFX       "1.3.6.1.2.1.2.2.1.7."
#define OID_IF_OPER_PFX        "1.3.6.1.2.1.2.2.1.8."
#define OID_IF_IN_OCT_PFX      "1.3.6.1.2.1.2.2.1.10."
#define OID_IF_IN_UCAST_PFX    "1.3.6.1.2.1.2.2.1.11."
#define OID_IF_IN_DISC_PFX     "1.3.6.1.2.1.2.2.1.13."
#define OID_IF_IN_ERR_PFX      "1.3.6.1.2.1.2.2.1.14."
#define OID_IF_OUT_OCT_PFX     "1.3.6.1.2.1.2.2.1.16."
#define OID_IF_OUT_UCAST_PFX   "1.3.6.1.2.1.2.2.1.17."
#define OID_IF_OUT_DISC_PFX    "1.3.6.1.2.1.2.2.1.19."
#define OID_IF_OUT_ERR_PFX     "1.3.6.1.2.1.2.2.1.20."
#define OID_IF_NAME_PFX        "1.3.6.1.2.1.31.1.1.1.1."
#define OID_IF_HC_IN_PFX       "1.3.6.1.2.1.31.1.1.1.6."
#define OID_IF_HC_OUT_PFX      "1.3.6.1.2.1.31.1.1.1.10."

/* Private Tycon MIB OID prefixes */
#define OID_POE_EXIST_PFX  "1.3.6.1.4.1.12284.5.2.1.1.2."
#define OID_POE_ADMIN_PFX  "1.3.6.1.4.1.12284.5.2.1.1.3."
#define OID_POE_OPER_PFX   "1.3.6.1.4.1.12284.5.2.1.1.4."
#define OID_POE_POWER_PFX  "1.3.6.1.4.1.12284.5.2.1.1.5."
#define OID_POE_CURR_PFX   "1.3.6.1.4.1.12284.5.2.1.1.6."
#define OID_POE_VOLT_PFX   "1.3.6.1.4.1.12284.5.2.1.1.7."
#define OID_POE_CLASS_PFX  "1.3.6.1.4.1.12284.5.2.1.1.8."

static int port_index(const char *oid, const char *prefix) {

    size_t len = strlen(prefix);
    char *end = NULL;
    long id = 0;

    if (strncmp(oid, prefix, len) != 0) {
        return -1;
    }

    id = strtol(oid + len, &end, 10);
    if (*end || id < 1 || id > EMU_MAX_PORTS) {
        return -1;
    }
    return (int)id;
}

int oid_get_unsigned(EmuModel *model, const char *oid, EmuUnsigned *number) {

    int idx = 0;
    uint8_t type = EMU_COUNTER32;
    uint64_t value = 0;

    if (!model || !oid || !number) {
        return STATUS_NOK;
    }

    if (strcmp(oid, OID_UPTIME) == 0) {
        type = EMU_TIMETICKS;
        value = model_uptime_ticks(model);
    } else if ((idx = port_index(oid, OID_IF_SPEED_PFX)) > 0) {
        type = EMU_GAUGE32;
        value = model->ports[idx - 1].speedMbps * 1000000U;
    } else if ((idx = port_index(oid, OID_IF_HC_IN_PFX)) > 0) {
        type = EMU_COUNTER64;
        value = model->ports[idx - 1].rxBytes;
    } else if ((idx = port_index(oid, OID_IF_HC_OUT_PFX)) > 0) {
        type = EMU_COUNTER64;
        value = model->ports[idx - 1].txBytes;
    } else if ((idx = port_index(oid, OID_IF_IN_OCT_PFX)) > 0) {
        value = (uint32_t)model->ports[idx - 1].rxBytes;
    } else if ((idx = port_index(oid, OID_IF_OUT_OCT_PFX)) > 0) {
        value = (uint32_t)model->ports[idx - 1].txBytes;
    } else if ((idx = port_index(oid, OID_IF_IN_UCAST_PFX)) > 0) {
        value = (uint32_t)model->ports[idx - 1].rxPackets;
    } else if ((idx = port_index(oid, OID_IF_OUT_UCAST_PFX)) > 0) {
        value = (uint32_t)model->ports[idx - 1].txPackets;
    } else if ((idx = port_index(oid, OID_IF_IN_ERR_PFX)) > 0) {
        value = (uint32_t)model->ports[idx - 1].rxErrors;
    } else if ((idx = port_index(oid, OID_IF_OUT_ERR_PFX)) > 0) {
        value = (uint32_t)model->ports[idx - 1].txErrors;
    } else if (port_index(oid, OID_IF_IN_DISC_PFX) > 0 ||
               port_index(oid, OID_IF_OUT_DISC_PFX) > 0) {
        value = 0;
    } else {
        return STATUS_NOK;
    }

    number->type = type;
    number->value = value;
    return STATUS_OK;
}

int oid_get_string(EmuModel *model, const char *oid, char *buf, size_t len) {

    int idx = 0;

    if (!model || !oid || !buf || len == 0) {
        return STATUS_NOK;
    }

    if (model->faults.readbackFail && !strcmp(oid, model->faults.readbackOid)) {
        return STATUS_NOK;
    }
    if (strcmp(oid, OID_LOAD_ADDRESS) == 0) {
        snprintf(buf, len, "%s", model->firmware.loadAddress);

    } else if (strcmp(oid, OID_LOAD_FILE) == 0) {
        snprintf(buf, len, "%s", model->firmware.loadFilename);

    } else if (strcmp(oid, OID_SERIAL) == 0) {
        snprintf(buf, len, "%s", model->info.serial);

    } else if (strcmp(oid, OID_MANUFACTURER) == 0) {
        snprintf(buf, len, "%s", model->info.manufacturer);

    } else if (strcmp(oid, OID_HWVER) == 0) {
        snprintf(buf, len, "%s", model->info.hardwareVersion);

    } else if (strcmp(oid, OID_SWVER) == 0) {
        snprintf(buf, len, "%s", model->info.softwareVersion);

    } else if (strcmp(oid, OID_SYS_TEMP) == 0) {
        snprintf(buf, len, "%d C", model->info.systemTempC);

    } else if (strcmp(oid, OID_AMB_TEMP) == 0) {
        snprintf(buf, len, "%d C", model->info.ambientTempC);

    } else if (strcmp(oid, OID_IN_VOLT) == 0) {
        snprintf(buf, len, "%.2f V",
                 ((double)model->info.inputVoltageMv) / 1000.0);

    } else if (strcmp(oid, OID_SYS_CURR) == 0) {
        snprintf(buf, len, "%.3f A",
                 ((double)model->info.systemCurrentMa) / 1000.0);

    } else if (strcmp(oid, OID_SYS_POWER) == 0) {
        snprintf(buf, len, "%.2f W",
                 ((double)model->info.systemPowerMw) / 1000.0);

    } else if ((idx = port_index(oid, OID_IF_NAME_PFX)) > 0 &&
               idx <= (int)model->portCount) {
        snprintf(buf, len, "%s", model->ports[idx - 1].name);

    } else if ((idx = port_index(oid, OID_IF_DESCR_PFX)) > 0 &&
               idx <= (int)model->portCount) {
        snprintf(buf, len, "%s", model->ports[idx - 1].name);

    } else {
        return STATUS_NOK;
    }

    return STATUS_OK;
}

int oid_get_int(EmuModel *model, const char *oid, int *value) {

    int idx = 0;

    if (!model || !oid || !value) {
        return STATUS_NOK;
    }

    if (model->faults.readbackFail && !strcmp(oid, model->faults.readbackOid)) {
        return STATUS_NOK;
    }

    if (strcmp(oid, OID_IF_NUMBER) == 0) {
        *value = (int)model->portCount;

    } else if (strcmp(oid, OID_LOAD_TYPE) == 0) {
        *value = model->firmware.loadType;

    } else if (strcmp(oid, OID_EXEC_STATUS) == 0) {
        *value = model->firmware.executeStatus;

    } else if (strcmp(oid, OID_POE_USED) == 0) {
        /*
         * switch.d expects this KPI in watts.
         * Emulator keeps internal value in milliwatts.
         */
        *value = (model->info.poeUsedMw + 500) / 1000;

    } else if (strcmp(oid, OID_POE_BUDGET) == 0) {
        /*
         * switch.d expects this KPI in watts.
         * Emulator keeps internal value in milliwatts.
         */
        *value = (model->info.poeBudgetMw + 500) / 1000;

    } else if (strcmp(oid, OID_ALARM_LINK) == 0) {
        *value = model->info.alarmLinkFailure;

    } else if (strcmp(oid, OID_ALARM_POE) == 0) {
        *value = model->info.alarmPoeFailure;

    } else if ((idx = port_index(oid, OID_IF_ADMIN_PFX)) > 0 &&
               idx <= (int)model->portCount) {
        *value = model->ports[idx - 1].adminUp ? 1 : 2;

    } else if ((idx = port_index(oid, OID_IF_OPER_PFX)) > 0 &&
               idx <= (int)model->portCount) {
        *value = model->ports[idx - 1].linkUp ? 1 : 2;

    } else if ((idx = port_index(oid, OID_POE_EXIST_PFX)) > 0 &&
               idx <= (int)model->portCount) {
        *value = model->ports[idx - 1].poeSupported;

    } else if ((idx = port_index(oid, OID_POE_ADMIN_PFX)) > 0 &&
               idx <= 8 && idx <= (int)model->portCount) {
        *value = model->ports[idx - 1].poeAdminEnabled;

    } else if ((idx = port_index(oid, OID_POE_OPER_PFX)) > 0 &&
               idx <= 8 && idx <= (int)model->portCount) {
        *value = model->ports[idx - 1].poeOperStatus;

    } else if ((idx = port_index(oid, OID_POE_POWER_PFX)) > 0 &&
               idx <= 8 && idx <= (int)model->portCount) {
        /*
         * switch.d expects port PoE power in watts.
         * Emulator keeps it in milliwatts.
         */
        *value = (model->ports[idx - 1].poePowerMw + 500) / 1000;

    } else if ((idx = port_index(oid, OID_POE_CURR_PFX)) > 0 &&
               idx <= 8 && idx <= (int)model->portCount) {
        /*
         * switch.d expects PoE current in mA and divides by 1000.
         */
        *value = model->ports[idx - 1].poeCurrentMa;

    } else if ((idx = port_index(oid, OID_POE_VOLT_PFX)) > 0 &&
               idx <= 8 && idx <= (int)model->portCount) {
        /*
         * switch.d expects PoE voltage in decivolts and divides by 10.
         * Emulator keeps it in millivolts.
         */
        *value = model->ports[idx - 1].poeVoltageMv / 100;

    } else if ((idx = port_index(oid, OID_POE_CLASS_PFX)) > 0 &&
               idx <= 8 && idx <= (int)model->portCount) {
        *value = model->ports[idx - 1].poeClassId;

    } else {
        return STATUS_NOK;
    }

    return STATUS_OK;
}

static int transfer_busy(const EmuFirmware *fw) {

    return fw->state == FW_PULLING || fw->state == FW_APPLYING ||
           fw->state == FW_REBOOTING;
}

int oid_set_string(EmuModel *model, const char *oid, const char *value) {

    EmuFirmware *fw = &model->firmware;
    struct in_addr address = {0};
    size_t len = strlen(value);

    if (!len || model->faults.snmpSetFail || transfer_busy(fw)) {
        return STATUS_NOK;
    }
    if (!strcmp(oid, OID_LOAD_ADDRESS) && len < sizeof(fw->loadAddress) &&
        inet_pton(AF_INET, value, &address) == 1) {
        if (!model->faults.ignoreSet) {
            memcpy(fw->loadAddress, value, len + 1);
        }
    } else if (!strcmp(oid, OID_LOAD_FILE) && len < sizeof(fw->loadFilename) &&
               value[0] != '.' &&
               strspn(value, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
                             "abcdefghijklmnopqrstuvwxyz.-_+") == len) {
        if (!model->faults.ignoreSet) {
            memcpy(fw->loadFilename, value, len + 1);
        }
    } else {
        return STATUS_NOK;
    }
    if (model->faults.readbackFail) {
        snprintf(model->faults.readbackOid, sizeof(model->faults.readbackOid),
                 "%s", oid);
    }
    return STATUS_OK;
}

int oid_set_int(EmuModel *model, const char *oid, int value) {

    EmuFirmware *fw = NULL;
    int idx = 0;
    int result = STATUS_NOK;

    if (!model || !oid || model->faults.snmpSetFail) {
        return STATUS_NOK;
    }

    fw = &model->firmware;
    if (strcmp(oid, OID_LOAD_TYPE) == 0) {
        if (value != 1 || transfer_busy(fw)) {
            return STATUS_NOK;
        }
        if (!model->faults.ignoreSet) {
            fw->loadType = value;
            fw->loadArmed = 1;
            fw->executeStatus = 1;
        }
        return STATUS_OK;
    }
    if (strcmp(oid, OID_EXECUTE) == 0) {
        if (value != 2 || !fw->loadArmed || transfer_busy(fw) ||
            !*fw->loadAddress || !*fw->loadFilename || !*fw->stagedVersion) {
            return STATUS_NOK;
        }
        if (!model->faults.ignoreSet) {
            fw->loadArmed = 0;
            fw->state = FW_PULLING;
            fw->executeStatus = 2;
            fw->stateSince = time(NULL);
        }
        return STATUS_OK;
    }

    if ((idx = port_index(oid, OID_IF_ADMIN_PFX)) > 0 &&
        (value == 1 || value == 2)) {
        result = model->faults.ignoreSet ? STATUS_OK :
                 model_set_port_admin(model, (unsigned int)idx, value == 1);
    } else if ((idx = port_index(oid, OID_POE_ADMIN_PFX)) > 0 &&
               model->ports[idx - 1].poeSupported &&
               (value == 0 || value == 1)) {
        result = model->faults.ignoreSet ? STATUS_OK :
                 model_set_port_poe(model, (unsigned int)idx, value);
    }

    if (result == STATUS_OK && model->faults.readbackFail) {
        snprintf(model->faults.readbackOid, sizeof(model->faults.readbackOid),
                 "%s", oid);
    }
    return result;
}

int oid_get_next(EmuModel *model, const char *oid, char *nextOid, size_t nextLen) {
    static const char *portPrefixes[] = {
        OID_IF_DESCR_PFX,
        OID_IF_SPEED_PFX,
        OID_IF_ADMIN_PFX,
        OID_IF_OPER_PFX,
        OID_IF_IN_OCT_PFX,
        OID_IF_IN_UCAST_PFX,
        OID_IF_IN_DISC_PFX,
        OID_IF_IN_ERR_PFX,
        OID_IF_OUT_OCT_PFX,
        OID_IF_OUT_UCAST_PFX,
        OID_IF_OUT_DISC_PFX,
        OID_IF_OUT_ERR_PFX,
        OID_IF_NAME_PFX,
        OID_IF_HC_IN_PFX,
        OID_IF_HC_OUT_PFX,
        OID_POE_EXIST_PFX,
        OID_POE_ADMIN_PFX,
        OID_POE_OPER_PFX,
        OID_POE_POWER_PFX,
        OID_POE_CURR_PFX,
        OID_POE_VOLT_PFX,
        OID_POE_CLASS_PFX,
        NULL
    };

    static const char *scalarOids[] = {
        OID_UPTIME,
        OID_IF_NUMBER,
        OID_SERIAL,
        OID_MANUFACTURER,
        OID_HWVER,
        OID_SWVER,
        OID_LOAD_ADDRESS,
        OID_LOAD_FILE,
        OID_LOAD_TYPE,
        OID_EXEC_STATUS,
        OID_POE_USED,
        OID_POE_BUDGET,
        OID_SYS_TEMP,
        OID_AMB_TEMP,
        OID_IN_VOLT,
        OID_SYS_CURR,
        OID_SYS_POWER,
        OID_ALARM_LINK,
        OID_ALARM_POE,
        NULL
    };

    char candidates[1024][128];
    int count = 0;

    for (int i = 0; scalarOids[i] != NULL && count < 1024; i++) {
        snprintf(candidates[count++], 128, "%s", scalarOids[i]);
    }

    for (int i = 0; portPrefixes[i] != NULL; i++) {
        for (int p = 1; p <= (int)model->portCount && count < 1024; p++) {
            /* SFP ports report unsupported and have no PoE controls. */
            if (p > 8 && !strncmp(portPrefixes[i], "1.3.6.1.4.1.12284.",
                                 strlen("1.3.6.1.4.1.12284.")) &&
                strcmp(portPrefixes[i], OID_POE_EXIST_PFX)) {
                continue;
            }
            snprintf(candidates[count++], 128, "%s%d", portPrefixes[i], p);
        }
    }

    const char *best = NULL;

    for (int i = 0; i < count; i++) {
        const char *a = oid;
        const char *b = candidates[i];
        const char *pa = a, *pb = b;
        int cmp = 0;

        while (*pa && *pb && cmp == 0) {
            long va = strtol(pa, (char **)&pa, 10);
            long vb = strtol(pb, (char **)&pb, 10);
            if (va < vb) cmp = -1;
            else if (va > vb) cmp = 1;
            if (*pa == '.') pa++;
            if (*pb == '.') pb++;
        }
        if (cmp == 0) {
            if (*pb) cmp = -1;
            else if (*pa) cmp = 1;
        }

        if (cmp < 0) {
            if (best == NULL) {
                best = candidates[i];
            } else {
                const char *x = candidates[i], *y = best;
                const char *px = x, *py = y;
                int c2 = 0;
                while (*px && *py && c2 == 0) {
                    long vx = strtol(px, (char **)&px, 10);
                    long vy = strtol(py, (char **)&py, 10);
                    if (vx < vy) c2 = -1;
                    else if (vx > vy) c2 = 1;
                    if (*px == '.') px++;
                    if (*py == '.') py++;
                }
                if (c2 == 0) {
                    if (*py) c2 = -1;
                    else if (*px) c2 = 1;
                }
                if (c2 < 0) best = candidates[i];
            }
        }
    }

    if (best == NULL) return STATUS_NOK;
    snprintf(nextOid, nextLen, "%s", best);
    return STATUS_OK;
}
