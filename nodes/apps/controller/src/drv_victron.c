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
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>
#include <math.h>
#include <sys/file.h>

#include "drv_victron.h"
#include "time_util.h"
#include "usys_log.h"

static int configure_serial(int fd, int baud) {
    struct termios tty = {0};
    speed_t speed = 0;

    if (tcgetattr(fd, &tty) != 0) {
        usys_log_error("victron: tcgetattr failed: %s", strerror(errno));
        return -1;
    }

    switch (baud) {
    case 19200:  speed = B19200;  break;
    case 9600:   speed = B9600;   break;
    case 115200: speed = B115200; break;
    default:
        usys_log_error("victron: unsupported baud rate %d", baud);
        return -1;
    }
    cfsetispeed(&tty, speed);
    cfsetospeed(&tty, speed);

    tty.c_cflag &= ~PARENB;
    tty.c_cflag &= ~CSTOPB;
    tty.c_cflag &= ~CSIZE;
    tty.c_cflag |= CS8;
    tty.c_cflag &= ~CRTSCTS;
    tty.c_cflag |= CREAD | CLOCAL;

    tty.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);
    tty.c_iflag &= ~(IXON | IXOFF | IXANY);
    tty.c_iflag &= ~(INLCR | ICRNL | IGNCR | ISTRIP | PARMRK);
    tty.c_oflag &= ~OPOST;

    tty.c_cc[VMIN]  = 0;
    tty.c_cc[VTIME] = 1;

    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        usys_log_error("victron: tcsetattr failed: %s", strerror(errno));
        return -1;
    }

    tcflush(fd, TCIFLUSH);
    return 0;
}

static const char *find_field(const VictronCtx *ctx, const char *label) {

    int i = 0;

    for (i = 0; i < ctx->field_count; i++) {
        if (strcmp(ctx->fields[i].label, label) == 0) {
            return ctx->fields[i].value;
        }
    }
    return NULL;
}

/* Map Victron CS enum values to driver-agnostic ChargeState */
static ChargeState map_charge_state(int cs) {
    switch (cs) {
    case VCS_OFF:                   return CHARGE_STATE_OFF;
    case VCS_LOW_POWER:             return CHARGE_STATE_OFF;
    case VCS_FAULT:                 return CHARGE_STATE_FAULT;
    case VCS_BULK:                  return CHARGE_STATE_BULK;
    case VCS_ABSORPTION:            return CHARGE_STATE_ABSORPTION;
    case VCS_REPEATED_ABSORPTION:   return CHARGE_STATE_ABSORPTION;
    case VCS_FLOAT:                 return CHARGE_STATE_FLOAT;
    case VCS_BATTERY_SAFE:          return CHARGE_STATE_FLOAT;
    case VCS_STORAGE:               return CHARGE_STATE_STORAGE;
    case VCS_EQUALIZE:              return CHARGE_STATE_EQUALIZE;
    case VCS_AUTO_EQUALIZE:         return CHARGE_STATE_EQUALIZE;
    case VCS_EXTERNAL_CONTROL:      return CHARGE_STATE_EXTERNAL;
    case VCS_STARTING:              return CHARGE_STATE_BULK;
    default:                        return CHARGE_STATE_UNKNOWN;
    }
}

/* Accept only a complete decimal integer in the wire field's range. */
static bool parse_integer(const char *text, int64_t min, int64_t max,
                          int64_t *value) {

    char *end = NULL;
    long long number = 0;

    if (!text || !*text || strspn(text, " \t\r\n\v\f") != 0) {
        return false;
    }

    errno = 0;
    number = strtoll(text, &end, 10);
    if (errno || end == text || *end || number < min || number > max) {
        return false;
    }

    *value = number;
    return true;
}

static bool parse_switch(const char *text, bool *state) {

    if (strcmp(text, "ON") == 0) {
        *state = true;
    } else if (strcmp(text, "OFF") == 0) {
        *state = false;
    } else {
        return false;
    }

    return true;
}

static void copy_identity(char *dest, size_t size, const char *value,
                          FieldStamp *stamp, const ControllerData *data) {

    size_t length = value ? strlen(value) : 0;

    if (!value) {
        return;
    }
    stamp->valid = length && length < size && strcmp(value, "---") != 0;
    stamp->frame = data->frame;
    stamp->monotonicMs = data->frameMonoMs;
    stamp->observedMs = data->lastFrameMs;
    if (stamp->valid) {
        memcpy(dest, value, length + 1);
    } else {
        dest[0] = '\0';
    }
}

static void update_identity(const VictronCtx *ctx, ControllerData *data) {

    const char *pid = find_field(ctx, VE_LABEL_PRODUCT_ID);
    const char *serial = find_field(ctx, VE_LABEL_SERIAL);

    /* Do not merge unverified readings into the first identified block. */
    if ((serial || pid) && (!data->serial[0] || !data->product_id[0])) {
        memset(data->fields, 0, sizeof(data->fields));
        data->firmware[0] = '\0';
        data->firmwareStamp.valid = false;
    }

    if (pid && (strlen(pid) != 6 || strncasecmp(pid, "0x", 2) ||
                strspn(pid + 2, "0123456789ABCDEFabcdef") != 4)) {
        pid = "";
    }
    if (serial && strpbrk(serial, " \t")) {
        serial = "";
    }

    copy_identity(data->serial, sizeof(data->serial), serial,
                  &data->serialStamp, data);
    copy_identity(data->product_id, sizeof(data->product_id), pid,
                  &data->pidStamp, data);
    copy_identity(data->firmware, sizeof(data->firmware),
                  find_field(ctx, VE_LABEL_FIRMWARE), &data->firmwareStamp, data);
}

static bool decode_field(ControllerData *data, ControllerField field,
                         const char *value) {

    int64_t raw = 0;
    int64_t min = 0;
    int64_t max = INT32_MAX;

    switch (field) {
    case FIELD_RELAY:
        return parse_switch(value, &data->relay_state);
    case FIELD_LOAD:
        return parse_switch(value, &data->load_output_state);
    case FIELD_CURRENT:
        min = INT32_MIN;
        break;
    case FIELD_TEMPERATURE:
        min = -273;
        max = INT16_MAX;
        break;
    case FIELD_ERROR:
    case FIELD_STATE:
        max = UINT8_MAX;
        break;
    case FIELD_YIELD_TOTAL:
    case FIELD_YIELD_TODAY:
        max = UINT32_MAX;
        break;
    default:
        break;
    }

    if (!parse_integer(value, min, max, &raw)) {
        return false;
    }

    switch (field) {
    case FIELD_VOLTAGE:
        data->batt_voltage_v = raw / 1000.0;
        break;
    case FIELD_CURRENT:
        data->batt_current_a = raw / 1000.0;
        break;
    case FIELD_PV_VOLTAGE:
        data->pv_voltage_v = raw / 1000.0;
        break;
    case FIELD_PV_POWER:
        data->pv_power_w = raw;
        break;
    case FIELD_YIELD_TOTAL:
        data->yield_total_kwh = raw / 100.0;
        break;
    case FIELD_YIELD_TODAY:
        data->yield_today_kwh = raw / 100.0;
        break;
    case FIELD_TEMPERATURE:
        data->temperature_c = raw;
        break;
    case FIELD_STATE:
        data->chargeStateRaw = (uint32_t)raw;
        data->charge_state = map_charge_state((int)raw);
        break;
    case FIELD_ERROR:
        data->error_code = (uint32_t)raw;
        break;
    case FIELD_LOAD_CURRENT:
        data->load_current_a = raw / 1000.0;
        break;
    default:
        return false;
    }

    return true;
}

static void fields_to_data(VictronCtx *ctx, ControllerData *out) {

    static const char *const labels[FIELD_COUNT] = {
        [FIELD_VOLTAGE]      = VE_LABEL_VOLTAGE,
        [FIELD_CURRENT]      = VE_LABEL_CURRENT,
        [FIELD_PV_VOLTAGE]   = VE_LABEL_PV_VOLTAGE,
        [FIELD_PV_POWER]     = VE_LABEL_PV_POWER,
        [FIELD_YIELD_TOTAL]  = VE_LABEL_YIELD_TOTAL,
        [FIELD_YIELD_TODAY]  = VE_LABEL_YIELD_TODAY,
        [FIELD_TEMPERATURE]  = VE_LABEL_TEMP,
        [FIELD_STATE]        = VE_LABEL_CHARGE_STATE,
        [FIELD_ERROR]        = VE_LABEL_ERROR,
        [FIELD_LOAD]         = VE_LABEL_LOAD,
        [FIELD_LOAD_CURRENT] = VE_LABEL_LOAD_CURRENT,
        [FIELD_RELAY]        = VE_LABEL_RELAY
    };
    ControllerData *data = &ctx->cached_data;
    FieldStamp *stamp = NULL;
    const char *value = NULL;
    uint64_t nowMs = time_monotonic_ms();
    int field = 0;

    /* A fixed UART can stay open when the remote charger is unplugged.
     * Reacquire identity as well as measurements after a read failure. */
    if (!data->comm_ok) {
        memset(data, 0, sizeof(*data));
    }

    data->frame = ctx->frames_received;
    data->lastFrameMs = ctx->last_frame_ts;
    data->frameMonoMs = nowMs;
    data->comm_ok = true;
    data->comm_errors = 0;
    data->batt_soc_pct = -1;

    update_identity(ctx, data);

    /* An omitted field keeps its own age. An explicit bad value expires it. */
    for (field = 0; field < FIELD_COUNT; field++) {
        value = find_field(ctx, labels[field]);
        if (!value) {
            continue;
        }

        stamp = &data->fields[field];
        stamp->valid = decode_field(data, field, value);
        if (stamp->valid) {
            stamp->frame = data->frame;
            stamp->monotonicMs = nowMs;
            stamp->observedMs = data->lastFrameMs;
            data->timestamp_ms = data->lastFrameMs;
        }
    }

    if (!data->fields[FIELD_TEMPERATURE].valid) {
        data->temperature_c = NAN;
    }

    data->relay_available = data->fields[FIELD_RELAY].valid;
    data->load_output_available = data->fields[FIELD_LOAD].valid;
    data->pv_current_a = NAN;

    if (data->fields[FIELD_PV_VOLTAGE].valid &&
        data->fields[FIELD_PV_POWER].valid &&
        data->fields[FIELD_PV_VOLTAGE].frame ==
            data->fields[FIELD_PV_POWER].frame &&
        data->pv_voltage_v > 0) {
        data->pv_current_a = data->pv_power_w / data->pv_voltage_v;
    }

    *out = *data;
}

static int read_frame(VictronCtx *ctx, int stopFd, int delayMs) {

    VeDirectResult result = VE_MORE;

    result = vedirect_read_until(&ctx->stream, ctx->fd, VICTRON_FRAME_TIMEOUT_MS,
                                 ctx->fields, &ctx->field_count, stopFd, delayMs);

    ctx->checksum_errors = ctx->stream.checksumErrors;
    ctx->parse_errors = ctx->stream.parseErrors;
    ctx->frame_valid = result == VE_FRAME_OK;

    if (ctx->frame_valid) {
        ctx->frames_received++;
        ctx->last_frame_ts = time_now_ms();
    }

    return result;
}

/*
 * Public driver interface
 */

int victron_open(void *vctx, const char *port, int baud) {

    VictronCtx *ctx = vctx;

    if (!ctx || !port) {
        return -1;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->fd = open(port, O_RDONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (ctx->fd < 0) {
        return -1;
    }

    if (baud <= 0) {
        baud = VICTRON_BAUD_RATE;
    }

    if (flock(ctx->fd, LOCK_EX | LOCK_NB) != 0 ||
        configure_serial(ctx->fd, baud) != 0) {
        close(ctx->fd);
        ctx->fd = -1;
        return -1;
    }

    snprintf(ctx->port, sizeof(ctx->port), "%s", port);
    ctx->baud = baud;
    usys_log_info("victron: opened %s at %d baud", port, baud);
    return 0;
}

void victron_close(void *vctx) {

    VictronCtx *ctx = vctx;

    if (!ctx || ctx->fd < 0) {
        return;
    }

    close(ctx->fd);
    ctx->fd = -1;
    usys_log_info("victron: closed %s (frames=%u, checksum_err=%u, parse_err=%u)",
                  ctx->port, ctx->frames_received,
                  ctx->checksum_errors, ctx->parse_errors);
}

static int read_data(void *vctx, ControllerData *out, int stopFd, int delayMs) {

    VictronCtx *ctx = vctx;
    int result = VE_INVALID;

    if (!ctx || !out) {
        return VE_INVALID;
    }
    if (ctx->fd < 0) {
        return VE_DISCONNECTED;
    }

    result = read_frame(ctx, stopFd, delayMs);
    if (result == VE_FRAME_OK) {
        fields_to_data(ctx, out);
    } else if (result != VE_STOPPED) {
        /* A timed out fragment cannot belong to the next session. */
        ctx->stream.used = 0;
        ctx->cached_data.comm_ok = false;
        ctx->cached_data.comm_errors++;
        *out = ctx->cached_data;
    }

    return result;
}

int victron_read_data(void *vctx, ControllerData *out) {

    return read_data(vctx, out, -1, 0);
}

const ControllerDriver victron_driver = {
    .name        = "victron",
    .description = "Victron VE.Direct (MPPT SmartSolar/BlueSolar)",
    .open        = victron_open,
    .close       = victron_close,
    .read_data   = read_data,
    .set_absorption_voltage = NULL,
    .set_float_voltage      = NULL,
    .set_charge_mode        = NULL,
    .set_relay              = NULL,
    .set_load_output        = NULL,
    .ctx_size    = sizeof(VictronCtx)
};
