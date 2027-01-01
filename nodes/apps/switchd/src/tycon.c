/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

#include "driver.h"
#include "snmp_client.h"
#include "tycon_units.h"
#include "utils.h"
#include "log.h"

#include "usys_log.h"

/* Standard IF-MIB/MIB-II */
static const uint32_t OID_sysUpTime[] = {
    1, 3, 6, 1, 2, 1, 1, 3, 0
};

static const uint32_t OID_ifNumber[] = {
    1, 3, 6, 1, 2, 1, 2, 1, 0
};

static const uint32_t OID_ifDescr[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 2
};

static const uint32_t OID_ifSpeed[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 5
};

static const uint32_t OID_ifAdminStatus[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 7
};

static const uint32_t OID_ifOperStatus[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 8
};

static const uint32_t OID_ifInOctets[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 10
};

static const uint32_t OID_ifInUcast[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 11
};

static const uint32_t OID_ifInDiscards[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 13
};

static const uint32_t OID_ifInErrors[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 14
};

static const uint32_t OID_ifOutOctets[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 16
};

static const uint32_t OID_ifOutUcast[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 17
};

static const uint32_t OID_ifOutDiscards[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 19
};

static const uint32_t OID_ifOutErrors[] = {
    1, 3, 6, 1, 2, 1, 2, 2, 1, 20
};

static const uint32_t OID_ifName[] = {
    1, 3, 6, 1, 2, 1, 31, 1, 1, 1, 1
};

static const uint32_t OID_ifHCInOctets[] = {
    1, 3, 6, 1, 2, 1, 31, 1, 1, 1, 6
};

static const uint32_t OID_ifHCOutOctets[] = {
    1, 3, 6, 1, 2, 1, 31, 1, 1, 1, 10
};

/* Tycon/IMI enterprise MIB: 1.3.6.1.4.1.12284.5 */
static const uint32_t OID_serialNumber[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 7, 0
};

static const uint32_t OID_manufactureName[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 8, 0
};

static const uint32_t OID_hardwareVersion[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 9, 0
};

static const uint32_t OID_softwareVersion[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 10, 0
};

static const uint32_t OID_commonLoadTftpAddress[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 11, 0
};

static const uint32_t OID_commonLoadTftpFileName[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 12, 0
};

static const uint32_t OID_commonLoadType[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 13, 0
};

static const uint32_t OID_commonLoadExecute[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 14, 0
};

static const uint32_t OID_commonLoadExecuteStatus[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 15, 0
};

static const uint32_t OID_sysSaveToNvm[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 1, 0
};

static const uint32_t OID_sysReset[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 1, 2, 0
};

static const uint32_t OID_poeExist[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 1, 1, 2
};

static const uint32_t OID_poeAdmin[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 1, 1, 3
};

static const uint32_t OID_poeOperStatus[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 1, 1, 4
};

static const uint32_t OID_poePower[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 1, 1, 5
};

static const uint32_t OID_poeCurrent[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 1, 1, 6
};

static const uint32_t OID_poeVoltage[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 1, 1, 7
};

static const uint32_t OID_poeClass[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 1, 1, 8
};

static const uint32_t OID_poeTotalPowerConsumption[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 2, 0
};

static const uint32_t OID_poeTotalMaxPower[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 2, 3, 0
};

static const uint32_t OID_industrySystemTemperature[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 6, 3, 0
};

static const uint32_t OID_industryAmbientTemperature[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 6, 6, 0
};

static const uint32_t OID_industryPowerIn[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 6, 13, 0
};

static const uint32_t OID_industrySystemCurrent[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 6, 14, 0
};

static const uint32_t OID_industrySystemPower[] = {
    1, 3, 6, 1, 4, 1, 12284, 5, 6, 17, 0
};

typedef struct {
    SnmpSession session;
    TyconProfile profile;
} TyconPriv;

#define OID_SIZE(oid) (sizeof(oid) / sizeof((oid)[0]))

static int read_text(const SnmpValue *value, char *dst, size_t size) {

    size_t len = 0;
    size_t i = 0;

    if (value->type != SNMP_VALUE_STRING) {
        return SWITCHD_ERR_PROTOCOL;
    }

    len = strnlen(value->stringValue, sizeof(value->stringValue));
    if (!len || len >= sizeof(value->stringValue) || len >= size) {
        return SWITCHD_ERR_PROTOCOL;
    }
    for (i = 0; i < len; i++) {
        if ((unsigned char)value->stringValue[i] < ' ' ||
            (unsigned char)value->stringValue[i] > 126) {
            return SWITCHD_ERR_PROTOCOL;
        }
    }

    memcpy(dst, value->stringValue, len + 1);
    return SWITCHD_OK;
}

static int get_string(SnmpSession *session, const uint32_t *oid,
                      size_t oidLen, char *dst, size_t size) {

    SnmpVarBind vb = {0};
    int ret = SWITCHD_OK;

    ret = snmp_get(session, oid, oidLen, &vb);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    return read_text(&vb.value, dst, size);
}

static int get_int(SnmpSession *s,
                   const uint32_t *oid,
                   size_t oidLen,
                   int64_t *value) {

    SnmpVarBind vb = {0};
    int ret = SWITCHD_OK;

    ret = snmp_get(s, oid, oidLen, &vb);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    if (vb.value.type == SNMP_VALUE_INT) {
        *value = vb.value.intValue;
    } else if ((vb.value.type == SNMP_VALUE_UINT ||
                vb.value.type == SNMP_VALUE_COUNTER32 ||
                vb.value.type == SNMP_VALUE_GAUGE32 ||
                vb.value.type == SNMP_VALUE_COUNTER64) &&
               vb.value.uintValue <= INT64_MAX) {
        *value = (int64_t)vb.value.uintValue;
    } else {
        return SWITCHD_ERR_PROTOCOL;
    }

    return SWITCHD_OK;
}

static void copy_snmp_string(char *dst, size_t dstLen, const char *src) {

    size_t n = 0;

    if (!dst || dstLen == 0 || !src) {
        return;
    }

    n = strlen(src);
    if (n >= dstLen) {
        n = dstLen - 1;
    }

    memcpy(dst, src, n);
    dst[n] = '\0';
}

typedef struct {
    const uint32_t *oid;
    size_t oidLen;
    SwitchPortField field;
    SnmpValueType type;
} PortColumn;

typedef struct {
    const PortColumn *column;
    TyconProfile profile;
    SwitchPortState rows[SWITCHD_MAX_PORTS];
    uint32_t count;
} WalkCtx;

#define COLUMN(oid, field, type) \
    {oid, OID_SIZE(oid), SWITCH_PORT_##field, SNMP_VALUE_##type}

/* Prefer ifName and HC counters only when that row has a valid reply. */
static const PortColumn portColumns[] = {
    COLUMN(OID_ifDescr,       NAME,        STRING),
    COLUMN(OID_ifName,        NAME,        STRING),
    COLUMN(OID_ifAdminStatus, ADMIN,       INT),
    COLUMN(OID_ifOperStatus,  LINK,        INT),
    COLUMN(OID_ifSpeed,       SPEED,       GAUGE32),
    COLUMN(OID_ifInOctets,    RX_BYTES,    COUNTER32),
    COLUMN(OID_ifOutOctets,   TX_BYTES,    COUNTER32),
    COLUMN(OID_ifHCInOctets,  RX_BYTES,    COUNTER64),
    COLUMN(OID_ifHCOutOctets, TX_BYTES,    COUNTER64),
    COLUMN(OID_ifInUcast,     RX_PACKETS,  COUNTER32),
    COLUMN(OID_ifOutUcast,    TX_PACKETS,  COUNTER32),
    COLUMN(OID_ifInDiscards,  RX_DROPS,    COUNTER32),
    COLUMN(OID_ifOutDiscards, TX_DROPS,    COUNTER32),
    COLUMN(OID_ifInErrors,    RX_ERRORS,   COUNTER32),
    COLUMN(OID_ifOutErrors,   TX_ERRORS,   COUNTER32),
    COLUMN(OID_poeExist,      POE_SUPPORT, INT),
    COLUMN(OID_poeAdmin,      POE_ADMIN,   INT),
    COLUMN(OID_poeOperStatus, POE_OPER,    INT),
    COLUMN(OID_poeClass,      POE_CLASS,   INT),
    COLUMN(OID_poePower,      POWER,       INT),
    COLUMN(OID_poeVoltage,    VOLTAGE,     INT),
    COLUMN(OID_poeCurrent,    CURRENT,     INT)
};

#undef COLUMN

static void record_result(SwitchReadQuality *quality, uint32_t field,
                          int ret) {

    if (ret == SWITCHD_OK) {
        observe_field(quality, field);
        quality->valid |= field;
        quality->invalid &= ~field;
        quality->unsupported &= ~field;
    } else if (!(quality->valid & field)) {
        if (ret == SWITCHD_ERR_UNSUPPORTED || ret == SWITCHD_ERR_NOTFOUND) {
            quality->unsupported |= field;
        } else if (ret == SWITCHD_ERR_PROTOCOL) {
            quality->invalid |= field;
        }
    }
}

static SwitchPortState *find_row(WalkCtx *walk, uint32_t id) {

    SwitchPortState *port = NULL;
    uint32_t i = 0;

    for (i = 0; i < walk->count; i++) {
        if (walk->rows[i].id == id) {
            return &walk->rows[i];
        }
    }
    if (walk->count == SWITCHD_MAX_PORTS) {
        return NULL;
    }

    port = &walk->rows[walk->count++];
    *port = (SwitchPortState){
        .id = id,
        .powerWatts = NAN,
        .currentAmps = NAN,
        .voltage = NAN
    };
    if (id <= 10) {
        snprintf(port->media, sizeof(port->media), "%s",
                 id <= 8 ? "copper" : "sfp");
    }

    return port;
}

static int read_port_value(const WalkCtx *walk, SwitchPortState *port,
                           const SnmpValue *value) {

    SwitchPortField field = walk->column->field;
    uint64_t number = 0;

    if (value->type != walk->column->type) {
        return SWITCHD_ERR_PROTOCOL;
    }

    if (field == SWITCH_PORT_NAME) {
        return read_text(value, port->name, sizeof(port->name));
    }

    if (value->type == SNMP_VALUE_INT) {
        if (value->intValue < 0 || value->intValue > INT32_MAX) {
            return SWITCHD_ERR_PROTOCOL;
        }
        number = (uint64_t)value->intValue;
    } else {
        number = value->uintValue;
        if (value->type != SNMP_VALUE_COUNTER64 && number > UINT32_MAX) {
            return SWITCHD_ERR_PROTOCOL;
        }
    }

    switch (field) {
    case SWITCH_PORT_ADMIN:
    case SWITCH_PORT_LINK:
        if (number != 1 && number != 2) {
            return SWITCHD_ERR_PROTOCOL;
        }
        if (field == SWITCH_PORT_ADMIN) {
            port->adminUp = number == 1;
        } else {
            port->linkUp = number == 1;
        }
        break;
    case SWITCH_PORT_POE_SUPPORT:
    case SWITCH_PORT_POE_ADMIN:
    case SWITCH_PORT_POE_OPER:
        if (number > 1) {
            return SWITCHD_ERR_PROTOCOL;
        }
        if (field == SWITCH_PORT_POE_SUPPORT) {
            port->poeSupported = number == 1;
        } else if (field == SWITCH_PORT_POE_ADMIN) {
            port->poeEnabled = number == 1;
        } else {
            port->poeOperational = number == 1;
        }
        break;
    case SWITCH_PORT_POE_CLASS:
        if (number > 8) {
            return SWITCHD_ERR_PROTOCOL;
        }
        port->poeClass = (int)number;
        break;
    case SWITCH_PORT_SPEED:
        port->speedBps = number;
        break;
    case SWITCH_PORT_RX_BYTES:
        port->rxBytes = number;
        break;
    case SWITCH_PORT_TX_BYTES:
        port->txBytes = number;
        break;
    case SWITCH_PORT_RX_PACKETS:
        port->rxPackets = number;
        break;
    case SWITCH_PORT_TX_PACKETS:
        port->txPackets = number;
        break;
    case SWITCH_PORT_RX_ERRORS:
        port->rxErrors = number;
        break;
    case SWITCH_PORT_TX_ERRORS:
        port->txErrors = number;
        break;
    case SWITCH_PORT_RX_DROPS:
        port->rxDrops = number;
        break;
    case SWITCH_PORT_TX_DROPS:
        port->txDrops = number;
        break;
    case SWITCH_PORT_POWER:
        port->rawPower = (uint32_t)number;
        port->rawValid |= field;
        return tycon_decode_port(walk->profile, field, port->rawPower,
                                 &port->powerWatts);
    case SWITCH_PORT_CURRENT:
        port->rawCurrent = (uint32_t)number;
        port->rawValid |= field;
        return tycon_decode_port(walk->profile, field, port->rawCurrent,
                                 &port->currentAmps);
    case SWITCH_PORT_VOLTAGE:
        port->rawVoltage = (uint32_t)number;
        port->rawValid |= field;
        return tycon_decode_port(walk->profile, field, port->rawVoltage,
                                 &port->voltage);
    default:
        return SWITCHD_ERR_PROTOCOL;
    }

    return SWITCHD_OK;
}

static int read_port_row(const SnmpVarBind *vb, void *arg) {

    WalkCtx *walk = arg;
    const PortColumn *column = walk->column;
    SwitchPortState *port = NULL;
    uint32_t id = 0;
    int ret = SWITCHD_OK;

    if (vb->oidLen != column->oidLen + 1 ||
        memcmp(vb->oid, column->oid, column->oidLen * sizeof(uint32_t))) {
        return SWITCHD_ERR_PROTOCOL;
    }
    id = vb->oid[column->oidLen];
    if (!id || id > INT32_MAX) {
        return SWITCHD_ERR_PROTOCOL;
    }
    port = find_row(walk, id);
    if (!port) {
        return SWITCHD_ERR_PROTOCOL;
    }

    ret = read_port_value(walk, port, &vb->value);
    record_result(&port->quality, column->field, ret);
    return SWITCHD_OK;
}

static int tycon_init(SwitchdContext *ctx) {

    TyconPriv *priv = NULL;

    priv = calloc(1, sizeof(*priv));
    if (priv == NULL) {
        return SWITCHD_ERR_NOMEM;
    }

    snmp_session_init(&priv->session,
                      ctx->config.snmpHost,
                      ctx->config.snmpPort,
                      ctx->config.snmpCommunity,
                      ctx->config.snmpTimeoutMs,
                      ctx->config.snmpRetries);

    ctx->driver->priv = priv;

    return SWITCHD_OK;
}

static void tycon_cleanup(SwitchdContext *ctx) {

    if (ctx && ctx->driver && ctx->driver->priv) {
        free(ctx->driver->priv);
        ctx->driver->priv = NULL;
    }
}

static int tycon_probe(SwitchdContext *ctx) {

    TyconPriv *priv = NULL;
    char version[SWITCHD_NAME_LEN] = {0};
    int ret = SWITCHD_OK;

    if (!ctx || !ctx->driver || !ctx->driver->priv) {
        return SWITCHD_ERR_INVAL;
    }

    priv = ctx->driver->priv;
    usys_log_debug("tycon: probe snmp=%s:%d timeoutMs=%d retries=%d",
                   priv->session.host, priv->session.port,
                   priv->session.timeoutMs, priv->session.retries);

    ret = get_string(&priv->session, OID_softwareVersion,
                     OID_SIZE(OID_softwareVersion), version, sizeof(version));
    if (ret == SWITCHD_OK) {
        usys_log_info("tycon: probe ok sw='%s'", version);
    } else {
        usys_log_error("tycon: probe failed ret=%d", ret);
    }

    return ret;
}

static int tycon_refresh_info(SwitchdContext *ctx, SwitchInfo *info,
                              SwitchCapabilities *caps) {

    TyconPriv *priv = ctx->driver->priv;
    SnmpVarBind vb = {0};
    int ret = SWITCHD_OK;

    *info = (SwitchInfo){0};
    *caps = (SwitchCapabilities){0};

    ret = snmp_get(&priv->session, OID_ifNumber, OID_SIZE(OID_ifNumber),
                   &vb);
    if (ret != SWITCHD_OK) {
        return ret;
    }
    if (vb.value.type != SNMP_VALUE_INT || vb.value.intValue < 1 ||
        vb.value.intValue > SWITCHD_MAX_PORTS) {
        return SWITCHD_ERR_PROTOCOL;
    }

    /* The driver's target is not proof of the connected model. */
    snprintf(info->expectedModel, sizeof(info->expectedModel),
             "TP-SW8GAT/BT/24-SFP");
    get_string(&priv->session, OID_manufactureName,
               OID_SIZE(OID_manufactureName), info->vendor,
               sizeof(info->vendor));
    get_string(&priv->session, OID_serialNumber, OID_SIZE(OID_serialNumber),
               info->serial, sizeof(info->serial));
    get_string(&priv->session, OID_hardwareVersion,
               OID_SIZE(OID_hardwareVersion), info->hardwareVersion,
               sizeof(info->hardwareVersion));
    get_string(&priv->session, OID_softwareVersion,
               OID_SIZE(OID_softwareVersion), info->softwareVersion,
               sizeof(info->softwareVersion));

    info->portCount = (uint32_t)vb.value.intValue;
    info->reachable = true;
    snprintf(info->managementAddress, sizeof(info->managementAddress),
             "%s", ctx->config.snmpHost);
    info->updatedAt = time(NULL);

    caps->supportsPortAdmin = true;
    caps->supportsPoeControl = true;
    caps->supportsPoeCycle = true;
    caps->supportsPortCounters = true;
    caps->supportsPowerMetrics = true;
    caps->supportsSystemMetrics = true;
    caps->supportsFirmwareUpdate = true;
    caps->supportsSaveConfig = true;
    caps->maxPorts = info->portCount;

    return SWITCHD_OK;
}

static int tycon_refresh_ports(SwitchdContext *ctx, SwitchPortState *ports,
                               uint32_t *count) {

    TyconPriv *priv = ctx->driver->priv;
    WalkCtx walk = {.profile = priv->profile};
    const PortColumn *column = NULL;
    uint32_t rows = 0;
    uint32_t j = 0;
    size_t i = 0;
    int ret = SWITCHD_OK;
    int error = SWITCHD_ERR_NOTFOUND;
    time_t now = 0;

    *count = 0;
    for (i = 0; i < sizeof(portColumns) / sizeof(portColumns[0]); i++) {
        column = &portColumns[i];
        walk.column = column;
        walk.count = rows;

        /* Discard the entire column if its walk stops partway through. */
        memcpy(walk.rows, ports, rows * sizeof(*ports));
        ret = snmp_walk(&priv->session, column->oid, column->oidLen,
                        read_port_row, &walk);
        if (ret != SWITCHD_OK) {
            if (error == SWITCHD_ERR_NOTFOUND) {
                error = ret;
            }
            continue;
        }
        rows = walk.count;
        memcpy(ports, walk.rows, rows * sizeof(*ports));
    }

    now = time(NULL);
    for (j = 0; j < rows; j++) {
        if (!ports[j].quality.valid && !ports[j].rawValid) {
            error = SWITCHD_ERR_PROTOCOL;
            continue;
        }
        ports[j].present = true;
        ports[j].updatedAt = now;
        if (j != *count) {
            ports[*count] = ports[j];
        }
        (*count)++;
    }

    return *count ? SWITCHD_OK : error;
}

static void read_metric(TyconPriv *priv, SwitchKpis *kpis,
                        SwitchKpiField field, const uint32_t *oid,
                        size_t oidLen, double *out, int *error) {

    SnmpVarBind vb = {0};
    int ret = SWITCHD_OK;

    ret = snmp_get(&priv->session, oid, oidLen, &vb);
    if (ret == SWITCHD_OK) {
        ret = tycon_decode_kpi(priv->profile, field, &vb.value, out);
    }

    record_result(&kpis->quality, field, ret);
    if (ret == SWITCHD_ERR_PROTOCOL ||
        (ret != SWITCHD_OK && *error == SWITCHD_ERR_NOTFOUND)) {
        *error = ret;
    }
}

static int tycon_refresh_kpis(SwitchdContext *ctx, SwitchKpis *kpis) {

    TyconPriv *priv = ctx->driver->priv;
    int error = SWITCHD_ERR_NOTFOUND;

    *kpis = (SwitchKpis){
        .poeTotalPowerWatts = NAN,
        .poeMaxPowerWatts = NAN,
        .systemTemperatureC = NAN,
        .ambientTemperatureC = NAN,
        .systemPowerWatts = NAN,
        .systemCurrentAmps = NAN,
        .inputVoltage = NAN
    };

    /* .6.28 and .6.29 are writable. Live fault semantics are unverified. */
    kpis->quality.unsupported = SWITCH_KPI_LINK_ALARM | SWITCH_KPI_POE_ALARM;
    read_metric(priv, kpis, SWITCH_KPI_POE_TOTAL,
                OID_poeTotalPowerConsumption,
                OID_SIZE(OID_poeTotalPowerConsumption),
                &kpis->poeTotalPowerWatts, &error);
    read_metric(priv, kpis, SWITCH_KPI_POE_BUDGET, OID_poeTotalMaxPower,
                OID_SIZE(OID_poeTotalMaxPower),
                &kpis->poeMaxPowerWatts, &error);
    read_metric(priv, kpis, SWITCH_KPI_SYSTEM_TEMP,
                OID_industrySystemTemperature,
                OID_SIZE(OID_industrySystemTemperature),
                &kpis->systemTemperatureC, &error);
    read_metric(priv, kpis, SWITCH_KPI_AMBIENT_TEMP,
                OID_industryAmbientTemperature,
                OID_SIZE(OID_industryAmbientTemperature),
                &kpis->ambientTemperatureC, &error);
    read_metric(priv, kpis, SWITCH_KPI_SYSTEM_POWER, OID_industrySystemPower,
                OID_SIZE(OID_industrySystemPower),
                &kpis->systemPowerWatts, &error);
    read_metric(priv, kpis, SWITCH_KPI_SYSTEM_CURRENT,
                OID_industrySystemCurrent, OID_SIZE(OID_industrySystemCurrent),
                &kpis->systemCurrentAmps, &error);
    if (priv->profile == TYCON_EMULATOR) {
        read_metric(priv, kpis, SWITCH_KPI_INPUT_VOLTAGE, OID_industryPowerIn,
                    OID_SIZE(OID_industryPowerIn), &kpis->inputVoltage, &error);
    } else {
        kpis->quality.unsupported |= SWITCH_KPI_INPUT_VOLTAGE;
    }

    if (!kpis->quality.valid) {
        return error;
    }

    kpis->updatedAt = time(NULL);
    return SWITCHD_OK;
}

/* Bound direct GETs independently of the column walk configuration.
 * The transport never retries a SET. */
#define CONTROL_MAX_RETRIES 2

static int control_get(SnmpSession *session, const uint32_t *oid,
                       size_t oidLen, SnmpVarBind *vb) {

    SnmpSession readSession = *session;

    if (readSession.retries > CONTROL_MAX_RETRIES) {
        readSession.retries = CONTROL_MAX_RETRIES;
    }
    return snmp_get(&readSession, oid, oidLen, vb);
}

static int tycon_get_uptime(SwitchdContext *ctx, uint32_t *ticks) {

    TyconPriv *priv = NULL;
    SnmpVarBind vb = {0};
    int ret = SWITCHD_OK;

    if (!ctx || !ctx->driver || !ctx->driver->priv || !ticks) {
        return SWITCHD_ERR_INVAL;
    }
    priv = ctx->driver->priv;
    ret = control_get(&priv->session, OID_sysUpTime,
                      OID_SIZE(OID_sysUpTime), &vb);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    /* The SNMP decoder reserves SNMP_VALUE_UINT for TimeTicks. */
    if (vb.value.type != SNMP_VALUE_UINT || vb.value.uintValue > UINT32_MAX) {
        return SWITCHD_ERR_PROTOCOL;
    }
    *ticks = (uint32_t)vb.value.uintValue;
    return SWITCHD_OK;
}

/* ifAdminStatus is up(1)/down(2). Tycon PoE admin is on(1)/off(0).
 * Read the configured state, never infer it from link or PoE delivery. */
static int port_control(SwitchdContext *ctx, uint32_t portId,
                        SwitchPortField field, bool write, bool *enabled) {

    TyconPriv *priv = NULL;
    SnmpVarBind vb = {0};
    uint32_t oid[32] = {0};
    size_t len = 0;
    int32_t off = 0;
    bool actual = false;
    int ret = SWITCHD_OK;

    if (!ctx || !ctx->driver || !ctx->driver->priv || !enabled ||
        !portId || portId > INT32_MAX) {
        return SWITCHD_ERR_INVAL;
    }
    priv = ctx->driver->priv;
    if (field == SWITCH_PORT_ADMIN) {
        memcpy(oid, OID_ifAdminStatus, sizeof(OID_ifAdminStatus));
        len = OID_SIZE(OID_ifAdminStatus);
        off = 2;
    } else if (field == SWITCH_PORT_POE_ADMIN) {
        memcpy(oid, OID_poeAdmin, sizeof(OID_poeAdmin));
        len = OID_SIZE(OID_poeAdmin);
    } else {
        return SWITCHD_ERR_INVAL;
    }
    oid[len++] = portId;

    if (write) {
        ret = snmp_set_integer(&priv->session, oid, len, *enabled ? 1 : off);
        if (ret != SWITCHD_OK) {
            return ret;
        }
    }

    /* snmp_get checks the exact response OID, including the port index. */
    ret = control_get(&priv->session, oid, len, &vb);
    if (ret != SWITCHD_OK) {
        return ret;
    }
    if (vb.value.type != SNMP_VALUE_INT ||
        (vb.value.intValue != 1 && vb.value.intValue != off)) {
        return SWITCHD_ERR_PROTOCOL;
    }
    actual = vb.value.intValue == 1;
    if (write && actual != *enabled) {
        return SWITCHD_ERR_STATE;
    }
    *enabled = actual;
    return SWITCHD_OK;
}

static int tycon_get_port_admin(SwitchdContext *ctx, uint32_t portId,
                                bool *up) {

    return port_control(ctx, portId, SWITCH_PORT_ADMIN, false, up);
}

static int tycon_get_port_poe(SwitchdContext *ctx, uint32_t portId, bool *on) {

    return port_control(ctx, portId, SWITCH_PORT_POE_ADMIN, false, on);
}

static int tycon_set_port_admin(SwitchdContext *ctx, uint32_t portId, bool up) {

    return port_control(ctx, portId, SWITCH_PORT_ADMIN, true, &up);
}

static int tycon_set_port_poe(SwitchdContext *ctx, uint32_t portId, bool on) {

    return port_control(ctx, portId, SWITCH_PORT_POE_ADMIN, true, &on);
}

static int tycon_save_config(SwitchdContext *ctx) {

    TyconPriv *priv;

    priv = (TyconPriv *)ctx->driver->priv;

    return snmp_set_integer(&priv->session,
                            OID_sysSaveToNvm,
                            sizeof(OID_sysSaveToNvm) /
                            sizeof(OID_sysSaveToNvm[0]),
                            2);
}

static int tycon_reboot_switch(SwitchdContext *ctx) {

    TyconPriv *priv;

    priv = (TyconPriv *)ctx->driver->priv;

    return snmp_set_integer(&priv->session,
                            OID_sysReset,
                            sizeof(OID_sysReset) /
                            sizeof(OID_sysReset[0]),
                            2);
}

static int tycon_firmware_apply(SwitchdContext *ctx,
                                const SwitchFirmware *fw) {

    TyconPriv *priv;
    int ret;
    int64_t status;
    char tftpAddr[64];

    priv = (TyconPriv *)ctx->driver->priv;
    ret = SWITCHD_OK;
    status = 0;

    copy_snmp_string(tftpAddr, sizeof(tftpAddr), ctx->config.tftpBindIp);

    ret = snmp_set_string(&priv->session,
                          OID_commonLoadTftpAddress,
                          sizeof(OID_commonLoadTftpAddress) /
                          sizeof(OID_commonLoadTftpAddress[0]),
                          tftpAddr);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    ret = snmp_set_string(&priv->session,
                          OID_commonLoadTftpFileName,
                          sizeof(OID_commonLoadTftpFileName) /
                          sizeof(OID_commonLoadTftpFileName[0]),
                          fw->tftpFilename);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    ret = snmp_set_integer(&priv->session,
                           OID_commonLoadType,
                           sizeof(OID_commonLoadType) /
                           sizeof(OID_commonLoadType[0]),
                           1);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    ret = snmp_set_integer(&priv->session,
                           OID_commonLoadExecute,
                           sizeof(OID_commonLoadExecute) /
                           sizeof(OID_commonLoadExecute[0]),
                           2);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    for (int i = 0; i < 90; i++) {
        sleep(1);

        ret = get_int(&priv->session,
                      OID_commonLoadExecuteStatus,
                      sizeof(OID_commonLoadExecuteStatus) /
                      sizeof(OID_commonLoadExecuteStatus[0]),
                      &status);
        if (ret != SWITCHD_OK) {
            continue;
        }

        if (status == 2) {
            continue;
        }

        return (status == 3) ? SWITCHD_OK : SWITCHD_ERR_IO;
    }

    return SWITCHD_ERR_TIMEOUT;
}

int tycon_driver_attach(SwitchdContext *ctx) {

    SwitchDriver *driver;

    driver = calloc(1, sizeof(*driver));
    if (driver == NULL) {
        return SWITCHD_ERR_NOMEM;
    }

    driver->name               = "tycon_snmp";
    driver->ops.init           = tycon_init;
    driver->ops.cleanup        = tycon_cleanup;
    driver->ops.probe          = tycon_probe;
    driver->ops.refresh_info   = tycon_refresh_info;
    driver->ops.refresh_ports  = tycon_refresh_ports;
    driver->ops.refresh_kpis   = tycon_refresh_kpis;
    driver->ops.get_uptime     = tycon_get_uptime;
    driver->ops.get_port_admin = tycon_get_port_admin;
    driver->ops.get_port_poe   = tycon_get_port_poe;
    driver->ops.set_port_admin = tycon_set_port_admin;
    driver->ops.set_port_poe   = tycon_set_port_poe;
    driver->ops.save_config    = tycon_save_config;
    driver->ops.reboot_switch  = tycon_reboot_switch;
    driver->ops.firmware_apply = tycon_firmware_apply;

    ctx->driver = driver;

    return driver->ops.init(ctx);
}
