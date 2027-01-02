/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <jansson.h>

#include "json_types.h"
#include "policy.h"
#include "utils.h"

#include "usys_log.h"

#define POLICY_TMP_SUFFIX ".tmp.XXXXXX"
#define POLICY_MAX_BYTES (64U * 1024U)
#define POLICY_PORTS 10
#define POLICY_HASH_PREFIX "fnv64:"

static void set_err(char *err, size_t errLen, const char *msg) {

    if (err && errLen > 0) {
        snprintf(err, errLen, "%s", msg ? msg : "");
    }
}

const char *policy_state_to_str(SwitchPolicyState state) {

    switch (state) {
    case SWITCH_POLICY_STATE_MISSING:
        return "missing";
    case SWITCH_POLICY_STATE_LOADED:
        return "loaded";
    case SWITCH_POLICY_STATE_INVALID:
        return "invalid";
    default:
        return "unknown";
    }
}

const char *policy_type_to_str(SwitchPortPolicyType type) {

    switch (type) {
    case SWITCH_PORT_POLICY_PROTECTED:
        return "protected";
    case SWITCH_PORT_POLICY_FREE:
        return "free";
    case SWITCH_PORT_POLICY_NEVER_OFF_REMOTE:
        return "never_off_remote";
    case SWITCH_PORT_POLICY_DISABLED:
        return "disabled";
    case SWITCH_PORT_POLICY_UNKNOWN:
    default:
        return "unknown";
    }
}

const char *policy_action_to_str(SwitchPolicyAction action) {

    switch (action) {
    case SWITCH_POLICY_ACTION_ADMIN_UP:
        return "admin_up";
    case SWITCH_POLICY_ACTION_ADMIN_DOWN:
        return "admin_down";
    case SWITCH_POLICY_ACTION_POE_ON:
        return "poe_on";
    case SWITCH_POLICY_ACTION_POE_OFF:
        return "poe_off";
    case SWITCH_POLICY_ACTION_POE_CYCLE:
        return "poe_cycle";
    default:
        return "unknown";
    }
}

/* Front-panel assignments are fixed for this ten-port cNode profile. */
static const struct {
    const char *role;
    SwitchPortPolicyType policy;
} portMap[POLICY_PORTS] = {
    {"cnode",     SWITCH_PORT_POLICY_NEVER_OFF_REMOTE},
    {"spare",     SWITCH_PORT_POLICY_FREE},
    {"tower",     SWITCH_PORT_POLICY_PROTECTED},
    {"amplifier", SWITCH_PORT_POLICY_PROTECTED},
    {"external",  SWITCH_PORT_POLICY_FREE},
    {"external",  SWITCH_PORT_POLICY_FREE},
    {"external",  SWITCH_PORT_POLICY_FREE},
    {"uplink",    SWITCH_PORT_POLICY_PROTECTED},
    {"sfp",       SWITCH_PORT_POLICY_DISABLED},
    {"sfp",       SWITCH_PORT_POLICY_DISABLED}
};

static bool radio_port(uint32_t portId) {

    return portId == 3 || portId == 4;
}

static void policy_hash_body(const char *body,
                             size_t len,
                             char *dst,
                             size_t dstLen) {

    size_t i = 0;
    unsigned long long hash = 1469598103934665603ULL;

    if (dst == NULL || dstLen == 0) {
        return;
    }

    if (body != NULL) {
        for (i = 0; i < len; i++) {
            hash ^= (unsigned char)body[i];
            hash *= 1099511628211ULL;
        }
    }

    snprintf(dst, dstLen, POLICY_HASH_PREFIX "%016llx", hash);
}

static int read_policy_file(const char *path, char **body, size_t *bodyLen,
                            time_t *mtime) {

    struct stat before = {0};
    struct stat after = {0};
    int fd = -1;
    int ret = SWITCHD_ERR_IO;
    char *buffer = NULL;
    size_t size = 0;
    size_t used = 0;
    ssize_t bytes = 0;

    fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return errno == ENOENT ? SWITCHD_ERR_NOTFOUND : SWITCHD_ERR_IO;
    }

    if (fstat(fd, &before) != 0 || !S_ISREG(before.st_mode)) {
        goto done;
    }
    if (before.st_size <= 0 || before.st_size > POLICY_MAX_BYTES) {
        ret = SWITCHD_ERR_INVAL;
        goto done;
    }

    size = (size_t)before.st_size;
    buffer = calloc(1, size + 1);
    if (!buffer) {
        ret = SWITCHD_ERR_NOMEM;
        goto done;
    }
    while (used < size) {
        bytes = read(fd, buffer + used, size - used);
        if (bytes < 0 && errno == EINTR) {
            continue;
        }
        if (bytes <= 0) {
            goto done;
        }
        used += (size_t)bytes;
    }

    /* Refuse a file replaced or modified while we read it. */
    if (stat(path, &after) != 0 || before.st_dev != after.st_dev ||
        before.st_ino != after.st_ino || before.st_size != after.st_size ||
        before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec) {
        goto done;
    }

    *mtime = before.st_mtime;
    *body = buffer;
    *bodyLen = size;
    buffer = NULL;
    ret = SWITCHD_OK;

done:
    free(buffer);
    close(fd);
    return ret;
}

static int write_policy_file(const char *path, const char *body, size_t len) {

    char tmp[SWITCHD_STAGE_PATH_LEN + sizeof(POLICY_TMP_SUFFIX)] = {0};
    char dir[SWITCHD_STAGE_PATH_LEN] = {0};
    char *slash = NULL;
    int dirFd = -1;
    int fd = -1;
    int ret = SWITCHD_ERR_IO;
    size_t used = 0;
    ssize_t bytes = 0;

    if (!path || !*path || strlen(path) >= sizeof(dir)) {
        return SWITCHD_ERR_INVAL;
    }

    snprintf(dir, sizeof(dir), "%s", path);
    slash = strrchr(dir, '/');
    if (!slash) {
        snprintf(dir, sizeof(dir), ".");
    } else {
        slash[slash == dir ? 1 : 0] = '\0';
    }

    if (strcmp(dir, "/") && mkdir_p(dir, 0755) != 0) {
        return SWITCHD_ERR_IO;
    }
    dirFd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd < 0) {
        return SWITCHD_ERR_IO;
    }
    snprintf(tmp, sizeof(tmp), "%s%s", path, POLICY_TMP_SUFFIX);
    fd = mkstemp(tmp);
    if (fd < 0) {
        close(dirFd);
        return SWITCHD_ERR_IO;
    }

    while (used < len) {
        bytes = write(fd, body + used, len - used);
        if (bytes < 0 && errno == EINTR) {
            continue;
        }
        if (bytes <= 0) {
            goto done;
        }
        used += (size_t)bytes;
    }
    if (fsync(fd) != 0) {
        goto done;
    }
    ret = close(fd) == 0 ? SWITCHD_OK : SWITCHD_ERR_IO;
    fd = -1;
    if (ret || rename(tmp, path) != 0) {
        ret = SWITCHD_ERR_IO;
        goto done;
    }
    tmp[0] = '\0';
    if (fsync(dirFd) != 0) {
        ret = SWITCHD_ERR_IO;
    }

done:
    if (fd >= 0) {
        close(fd);
    }
    close(dirFd);
    if (tmp[0]) {
        unlink(tmp);
    }
    return ret;
}

static bool copy_json_str(JsonObj *root, const char *key,
                          char *dst, size_t dstLen) {

    JsonObj *entry = json_object_get(root, key);
    const char *value = json_string_value(entry);
    size_t len = json_string_length(entry);

    if (!entry) {
        dst[0] = '\0';
        return true;
    }
    if (!value || len >= dstLen || strlen(value) != len) {
        return false;
    }

    memcpy(dst, value, len + 1);
    return true;
}

static bool read_bool(JsonObj *root, const char *key, bool *value) {

    JsonObj *entry = json_object_get(root, key);

    if (entry && !json_is_boolean(entry)) {
        return false;
    }
    *value = json_is_true(entry);
    return true;
}

static bool parse_startup(JsonObj *root, SwitchPolicy *policy) {

    JsonObj *startup = json_object_get(root, "startup");
    JsonObj *value = NULL;
    const char *key = NULL;

    if (!startup) {
        return true;
    }
    if (!json_is_object(startup)) {
        return false;
    }
    json_object_foreach(startup, key, value) {
        if (!json_is_boolean(value)) {
            return false;
        }
        if (!strcmp(key, "enabled")) {
            policy->startupEnabled = json_is_true(value);
        } else if (!strcmp(key, "maintenance_hold")) {
            policy->maintenanceHold = json_is_true(value);
        } else if (!strcmp(key, "energy_hold")) {
            policy->energyHold = json_is_true(value);
        } else {
            return false;
        }
    }
    return true;
}

static bool parse_target(JsonObj *item, SwitchPortPolicy *port) {

    JsonObj *desired = json_object_get(item, "desired");
    const char *poe = NULL;

    if (!radio_port(port->port)) {
        return !desired && !json_object_get(item, "manual_hold");
    }

    if (!read_bool(item, "manual_hold", &port->manualHold)) {
        return false;
    }
    if (desired) {
        poe = json_string_value(json_object_get(desired, "poe"));
        if (json_object_size(desired) != 1 || !poe || strcmp(poe, "on")) {
            return false;
        }
        port->desiredOn = true;
    }
    return true;
}

static int parse_port(JsonObj *item, SwitchPolicy *out, char *err,
                      size_t errLen) {

    SwitchPortPolicy port = {0};
    JsonObj *id = json_object_get(item, "port");
    JsonObj *alias = json_object_get(item, JTAG_PORT_ID);
    const char *policy = json_string_value(json_object_get(item, "policy"));
    json_int_t portId = 0;
    uint32_t i = 0;
    uint32_t slot = 0;

    if (id && alias) {
        set_err(err, errLen, "ambiguous port number");
        return SWITCHD_ERR_INVAL;
    }
    portId = json_integer_value(id ? id : alias);
    if (portId <= 0 || portId > POLICY_PORTS) {
        set_err(err, errLen, "expected integer port 1 to 10");
        return SWITCHD_ERR_INVAL;
    }

    port.port = (uint32_t)portId;
    slot = port.port - 1;
    if (out->ports[slot].present) {
        set_err(err, errLen, "duplicate port policy");
        return SWITCHD_ERR_INVAL;
    }

    if (!copy_json_str(item, "role", port.role, sizeof(port.role)) ||
        !copy_json_str(item, JSON_KEY_NODE_ID, port.nodeId,
                       sizeof(port.nodeId)) ||
        !copy_json_str(item, "class", port.klass, sizeof(port.klass))) {
        set_err(err, errLen, "bad port policy strings");
        return SWITCHD_ERR_INVAL;
    }
    if (!policy || strcmp(port.role, portMap[slot].role) ||
        strcmp(policy, policy_type_to_str(portMap[slot].policy))) {
        set_err(err, errLen, "port role or permission conflicts with wiring");
        return SWITCHD_ERR_INVAL;
    }
    if (!parse_target(item, &port)) {
        set_err(err, errLen, "invalid radio startup target or manual hold");
        return SWITCHD_ERR_INVAL;
    }
    for (i = 0; i < POLICY_PORTS; i++) {
        if (port.nodeId[0] && !strcmp(port.nodeId, out->ports[i].nodeId)) {
            set_err(err, errLen, "duplicate port node_id");
            return SWITCHD_ERR_INVAL;
        }
    }

    port.policy = portMap[slot].policy;
    port.present = true;
    out->ports[slot] = port;
    return SWITCHD_OK;
}

static int parse_policy(JsonObj *root, SwitchPolicy *out, char *err,
                        size_t errLen) {

    JsonObj *ports = json_object_get(root, JTAG_PORTS);
    JsonObj *item = NULL;
    size_t index = 0;
    int ret = SWITCHD_OK;

    if (!copy_json_str(root, "site_id", out->siteId, sizeof(out->siteId)) ||
        !out->siteId[0] ||
        !copy_json_str(root, JTAG_SOURCE, out->source, sizeof(out->source)) ||
        !copy_json_str(root, "updated_at", out->updatedAt,
                       sizeof(out->updatedAt))) {
        set_err(err, errLen, "bad policy metadata or missing site_id");
        return SWITCHD_ERR_INVAL;
    }

    if (!parse_startup(root, out)) {
        set_err(err, errLen, "invalid startup options");
        return SWITCHD_ERR_INVAL;
    }

    if (json_array_size(ports) != POLICY_PORTS) {
        set_err(err, errLen, "policy must cover all ten ports");
        return SWITCHD_ERR_INVAL;
    }
    json_array_foreach(ports, index, item) {
        ret = parse_port(item, out, err, errLen);
        if (ret != SWITCHD_OK) {
            return ret;
        }
    }
    return SWITCHD_OK;
}

static int parse_policy_body(const char *body, size_t bodyLen,
                             SwitchPolicy *out, char *err, size_t errLen) {

    JsonErrObj jerr = {0};
    JsonObj *root = NULL;
    int ret = SWITCHD_OK;

    if (!body || !bodyLen || bodyLen > POLICY_MAX_BYTES) {
        set_err(err, errLen, "invalid policy body size");
        return SWITCHD_ERR_INVAL;
    }
    root = json_loadb(body, bodyLen, JSON_REJECT_DUPLICATES, &jerr);
    if (!root) {
        set_err(err, errLen, "invalid policy json or duplicate key");
        return SWITCHD_ERR_INVAL;
    }

    ret = parse_policy(root, out, err, errLen);
    json_decref(root);
    if (ret == SWITCHD_OK) {
        policy_hash_body(body, bodyLen, out->hash, sizeof(out->hash));
    }
    return ret;
}

bool policy_current(const SwitchdContext *ctx) {

    return ctx && ctx->policy.state == SWITCH_POLICY_STATE_LOADED &&
           !ctx->policy.error[0];
}

int policy_load(SwitchdContext *ctx) {

    if (!ctx) {
        return SWITCHD_ERR_INVAL;
    }
    ctx->policy = (SwitchPolicy){0};
    return policy_reload_if_changed(ctx);
}

int policy_reload_if_changed(SwitchdContext *ctx) {

    SwitchPolicy loaded = {0};
    SwitchPolicy *active = NULL;
    char *body = NULL;
    size_t bodyLen = 0;
    char err[SWITCHD_OP_DETAIL_LEN] = {0};
    int ret = SWITCHD_OK;
    bool changed = false;

    if (!ctx) {
        return SWITCHD_ERR_INVAL;
    }
    active = &ctx->policy;
    active->checkedAt = time(NULL);
    snprintf(active->path, sizeof(active->path), "%s", ctx->config.policyPath);

    /* An operator can replace a small policy twice in the same second.
     * Always validate its contents, even when mtime or hash matches. */
    ret = read_policy_file(active->path, &body, &bodyLen, &loaded.fileMtime);
    if (ret == SWITCHD_OK) {
        ret = parse_policy_body(body, bodyLen, &loaded, err, sizeof(err));
        free(body);
    } else if (ret == SWITCHD_ERR_NOTFOUND) {
        set_err(err, sizeof(err), "policy_file_missing");
    } else if (ret == SWITCHD_ERR_INVAL) {
        set_err(err, sizeof(err), "invalid policy file size");
    } else {
        set_err(err, sizeof(err), "policy_read_failed");
    }

    if (ret != SWITCHD_OK) {
        /* Keep the last validated assignments visible for diagnosis. */
        if (active->state != SWITCH_POLICY_STATE_LOADED) {
            active->state = ret == SWITCHD_ERR_NOTFOUND ?
                            SWITCH_POLICY_STATE_MISSING :
                            SWITCH_POLICY_STATE_INVALID;
        }
        if (strcmp(active->error, err)) {
            usys_log_warn("switchd: blocking port writes: %s", err);
        }
        set_err(active->error, sizeof(active->error), err);
        return ret;
    }

    changed = !policy_current(ctx) || strcmp(active->hash, loaded.hash);
    loaded.state = SWITCH_POLICY_STATE_LOADED;
    loaded.checkedAt = active->checkedAt;
    loaded.loadedAt = changed ? active->checkedAt : active->loadedAt;
    snprintf(loaded.path, sizeof(loaded.path), "%s", active->path);
    *active = loaded;
    if (changed) {
        usys_log_info("switchd: loaded policy path=%s hash=%s",
                      active->path, active->hash);
    }
    return SWITCHD_OK;
}

int policy_apply_body(SwitchdContext *ctx,
                      const char *body,
                      size_t bodyLen,
                      char *err,
                      size_t errLen) {

    SwitchPolicy loaded = {0};
    int ret = SWITCHD_OK;

    if (!ctx) {
        set_err(err, errLen, "no context");
        return SWITCHD_ERR_INVAL;
    }

    ret = parse_policy_body(body, bodyLen, &loaded, err, errLen);
    if (ret != SWITCHD_OK) {
        return ret;
    }

    ret = write_policy_file(ctx->config.policyPath, body, bodyLen);
    if (ret != SWITCHD_OK) {
        set_err(err, errLen, "failed to write policy file");
        return ret;
    }

    ret = policy_reload_if_changed(ctx);
    if (ret != SWITCHD_OK || strcmp(loaded.hash, ctx->policy.hash)) {
        set_err(err, errLen, "policy changed or could not be read back");
        return SWITCHD_ERR_IO;
    }
    return SWITCHD_OK;
}

const SwitchPortPolicy *policy_get_port(const SwitchdContext *ctx,
                                        uint32_t portId) {

    if (ctx == NULL || portId == 0 || portId > SWITCHD_MAX_PORTS) {
        return NULL;
    }

    if (!ctx->policy.ports[portId - 1].present) {
        return NULL;
    }

    return &ctx->policy.ports[portId - 1];
}

int policy_check_action(SwitchdContext *ctx,
                        uint32_t portId,
                        SwitchPolicyAction action,
                        const char *source,
                        char *err,
                        size_t errLen) {

    const SwitchPortPolicy *port = NULL;
    bool held = false;

    if (policy_reload_if_changed(ctx) != SWITCHD_OK || !policy_current(ctx)) {
        set_err(err, errLen, "port policy is not current");
        return SWITCHD_ERR_AUTH;
    }
    if (!source || strcmp(source, SWITCHD_POLICY_SOURCE_SITE_CONTROLLER)) {
        set_err(err, errLen, "trusted caller required");
        return SWITCHD_ERR_AUTH;
    }
    if (action < SWITCH_POLICY_ACTION_ADMIN_UP ||
        action > SWITCH_POLICY_ACTION_POE_CYCLE) {
        set_err(err, errLen, "unknown port action");
        return SWITCHD_ERR_INVAL;
    }

    /* Management and unused ports are observe-only for every caller. */
    port = policy_get_port(ctx, portId);
    if (!port || portId == 1 || portId >= 8) {
        set_err(err, errLen, "port is observe-only or outside the site map");
        return SWITCHD_ERR_AUTH;
    }
    if (port->policy == SWITCH_PORT_POLICY_FREE) {
        return SWITCHD_OK;
    }
    if (!radio_port(portId) || port->policy != SWITCH_PORT_POLICY_PROTECTED) {
        set_err(err, errLen, "port is disabled by policy");
        return SWITCHD_ERR_AUTH;
    }

    held = ctx->policy.maintenanceHold || ctx->policy.energyHold ||
           port->manualHold;
    if (held && (action == SWITCH_POLICY_ACTION_ADMIN_UP ||
                 action == SWITCH_POLICY_ACTION_POE_ON ||
                 action == SWITCH_POLICY_ACTION_POE_CYCLE)) {
        set_err(err, errLen, "radio startup is on hold");
        return SWITCHD_ERR_AUTH;
    }
    return SWITCHD_OK;
}

static void serialize_port(JsonObj *item, const SwitchPortPolicy *port) {

    json_object_set_new(item, "role", json_string(port->role));
    json_object_set_new(item, JSON_KEY_NODE_ID, json_string(port->nodeId));
    json_object_set_new(item, "class", json_string(port->klass));
    json_object_set_new(item, "policy",
                        json_string(policy_type_to_str(port->policy)));
    if (radio_port(port->port)) {
        json_object_set_new(item, "manual_hold",
                            json_boolean(port->manualHold));
        if (port->desiredOn) {
            json_object_set_new(item, "desired",
                                json_pack("{s:s}", "poe", "on"));
        }
    }
}

JsonObj *policy_serialize_overlay(const SwitchdContext *ctx,
                                  uint32_t portId) {

    const SwitchPortPolicy *port = policy_get_port(ctx, portId);
    JsonObj *json = json_object();

    if (!ctx) {
        return json;
    }

    json_object_set_new(json, JTAG_STATE,
                        json_string(policy_state_to_str(ctx->policy.state)));
    json_object_set_new(json, "hash", json_string(ctx->policy.hash));
    json_object_set_new(json, "current", json_boolean(policy_current(ctx)));
    if (port) {
        serialize_port(json, port);
    } else {
        json_object_set_new(json, "policy", json_string("unknown"));
    }
    return json;
}

JsonObj *policy_serialize(const SwitchdContext *ctx) {

    JsonObj *root = json_object();
    JsonObj *ports = json_array();
    JsonObj *item = NULL;
    const SwitchPortPolicy *port = NULL;
    uint32_t i = 0;

    if (ctx == NULL) {
        json_object_set_new(root, JTAG_PORTS, ports);
        return root;
    }

    json_object_set_new(root,
                        JTAG_STATE,
                        json_string(policy_state_to_str(ctx->policy.state)));
    json_object_set_new(root, "site_id", json_string(ctx->policy.siteId));
    json_object_set_new(root, JTAG_SOURCE, json_string(ctx->policy.source));
    json_object_set_new(root, "updated_at", json_string(ctx->policy.updatedAt));
    json_object_set_new(root, JTAG_PATH, json_string(ctx->policy.path));
    json_object_set_new(root, JTAG_ERROR, json_string(ctx->policy.error));
    json_object_set_new(root, "hash", json_string(ctx->policy.hash));
    json_object_set_new(root,
                        "loaded_at",
                        json_integer((json_int_t)ctx->policy.loadedAt));
    json_object_set_new(root,
                        "checked_at",
                        json_integer((json_int_t)ctx->policy.checkedAt));
    json_object_set_new(root,
                        "file_mtime",
                        json_integer((json_int_t)ctx->policy.fileMtime));

    json_object_set_new(root, "current", json_boolean(policy_current(ctx)));
    json_object_set_new(root, "startup", json_pack("{s:b,s:b,s:b}",
                        "enabled", ctx->policy.startupEnabled,
                        "maintenance_hold", ctx->policy.maintenanceHold,
                        "energy_hold", ctx->policy.energyHold));

    for (i = 0; i < POLICY_PORTS; i++) {
        port = &ctx->policy.ports[i];
        if (!port->present) {
            continue;
        }
        item = json_object();
        json_object_set_new(item, "port", json_integer(port->port));
        serialize_port(item, port);
        json_array_append_new(ports, item);
    }

    json_object_set_new(root, JTAG_PORTS, ports);
    return root;
}
