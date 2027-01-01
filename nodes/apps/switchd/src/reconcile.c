/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver.h"
#include "policy.h"
#include "reconcile.h"
#include "site.h"
#include "snapshot.h"
#include "utils.h"

typedef struct {
    uint32_t port;
    char text[SWITCHD_OP_DETAIL_LEN];
} Finding;

static bool fail(Finding *f, uint32_t port, const char *reason) {

    f->port = port;
    snprintf(f->text, sizeof(f->text), "%s", reason);
    return false;
}

static void report(SwitchdContext *ctx, const Site *site,
                   const char *result, uint32_t port, const char *reason) {

    SwitchDecision d = {0};

    d.port = port;
    d.ticks = site->ticks;
    d.holds = site->state.holds;
    d.lastCycle = site->state.lastCycle;
    snprintf(d.serial, sizeof(d.serial), "%s", site->profile.serial);
    snprintf(d.revision, sizeof(d.revision), "%s", site->policy.hash);
    snprintf(d.result, sizeof(d.result), "%s", result);
    snprintf(d.reason, sizeof(d.reason), "%s", reason);
    pthread_mutex_lock(&ctx->stateMutex);
    ctx->decision = d;
    pthread_mutex_unlock(&ctx->stateMutex);
}

static bool current_policy(SwitchdContext *ctx, SwitchPolicy *policy) {

    bool ok = false;

    pthread_mutex_lock(&ctx->policyMutex);
    ok = policy_reload_if_changed(ctx) == SWITCHD_OK && policy_current(ctx);
    *policy = ctx->policy;
    pthread_mutex_unlock(&ctx->policyMutex);
    return ok;
}

static bool matches_identity(const SwitchInfo *info, const SiteProfile *p) {

    return info->reachable && info->portCount == SITE_PORTS &&
           !strcmp(info->serial, p->serial) &&
           !strcmp(info->hardwareVersion, p->hardware) &&
           !strcmp(info->softwareVersion, p->firmware);
}

static bool check_ports(SwitchdContext *view, const Site *site,
                        bool startup, Finding *f) {

    SwitchPortState *p = NULL;
    uint32_t i = 0;
    uint32_t required = 0;

    if (!view->snapshot.info.fresh ||
        !matches_identity(&view->info, &site->profile)) {
        return fail(f, 0, "missing or mismatched serial, revision or port count");
    }
    if (!view->snapshot.ports.fresh || view->portCount != SITE_PORTS) {
        return fail(f, 0, "ten current port rows required");
    }

    for (i = 1; i <= SITE_PORTS; i++) {
        p = switchd_get_port(view, i);
        required = SWITCH_PORT_NAME | SWITCH_PORT_ADMIN | SWITCH_PORT_LINK;
        if (i <= 8) {
            required |= SWITCH_PORT_POE_ADMIN | SWITCH_PORT_POE_OPER |
                        SWITCH_PORT_POE_SUPPORT;
        }
        if (!p || !p->present || (p->quality.valid & required) != required) {
            return fail(f, i, "missing port, name, admin, link or PoE state");
        }
        if (strcmp(p->name, site->profile.names[i - 1])) {
            return fail(f, i, "ifName does not match commissioned ifIndex");
        }
        if (i <= 8 && !p->poeSupported) {
            return fail(f, i, "expected PoE support");
        }
        if (i == 1 && (!p->adminUp || !p->linkUp || !p->poeEnabled ||
                       !p->poeOperational)) {
            return fail(f, i, "cNode requires Ethernet and PoE delivery");
        }
        if (i == 8 && (!p->adminUp || p->poeEnabled || p->poeOperational)) {
            return fail(f, i, "backhaul requires admin up and PoE off");
        }
        if (i >= 9 && (p->adminUp || p->poeSupported)) {
            return fail(f, i, "SFP requires admin down and no PoE");
        }
        if (startup && (i == 3 || i == 4) && !p->adminUp) {
            return fail(f, i, "radio Ethernet disabled");
        }
        if (startup && (i == 2 || (i >= 5 && i <= 7)) &&
            (p->poeEnabled || p->poeOperational)) {
            return fail(f, i, "unexpected spare or external load");
        }
    }
    return true;
}

static bool headroom(const SwitchdContext *view, const Site *site,
                     uint32_t port, Finding *f) {

    const SwitchKpis *kpis = &view->kpis;
    uint32_t mask = SWITCH_KPI_POE_TOTAL | SWITCH_KPI_POE_BUDGET;
    double watts = site->profile.startWatts[port - 3];

    if (!view->snapshot.kpis.fresh || (kpis->quality.valid & mask) != mask ||
        kpis->poeTotalPowerWatts < 0 ||
        kpis->poeMaxPowerWatts - kpis->poeTotalPowerWatts < watts) {
        return fail(f, port, "insufficient or unknown PoE headroom");
    }
    return true;
}

static bool load_site(SwitchdContext *ctx, Site *site, Finding *f) {

    int ret = SWITCHD_OK;

    if (!site_profile(ctx, site)) {
        return fail(f, 0, "commissioning or BT verification missing or invalid");
    }
    if (!site_load(site)) {
        return fail(f, 0, "unreadable or invalid switch decision record");
    }

    pthread_mutex_lock(&ctx->driverMutex);
    ret = ctx->driver->ops.get_uptime(ctx, &site->ticks);
    pthread_mutex_unlock(&ctx->driverMutex);
    if (ret != SWITCHD_OK) {
        return fail(f, 0, "switch uptime unavailable");
    }
    return true;
}

static bool held(const Site *site, uint32_t port) {

    return site->policy.maintenanceHold || site->policy.energyHold ||
           site->policy.ports[port - 1].manualHold ||
           (site->state.holds & (1U << (port - 3)));
}

/* Serialize the final checks and SET with the driver. Neither the state
 * mutex nor the policy mutex is held across network I/O. */
static int change_port(SwitchdContext *ctx, Site *site, uint32_t port,
                       bool poe, bool target, bool expected, Finding *f) {

    SwitchDriverOps *ops = &ctx->driver->ops;
    SwitchPolicy policy = {0};
    SwitchInfo info = {0};
    SwitchCapabilities caps = {0};
    Site latest = {.policy = site->policy};
    uint32_t ticks = 0;
    bool actual = false;
    bool stop = false;
    int ret = SWITCHD_ERR_STATE;
    int readRet = SWITCHD_OK;
    int (*readPort)(SwitchdContext *, uint32_t, bool *) =
        poe ? ops->get_port_poe : ops->get_port_admin;

    f->port = port;
    if (port < 2 || port > 7) {
        fail(f, port, "port or policy disallows mutation");
        return SWITCHD_ERR_AUTH;
    }

    pthread_mutex_lock(&ctx->driverMutex);
    if (ops->refresh_info(ctx, &info, &caps) != SWITCHD_OK ||
        !matches_identity(&info, &site->profile) ||
        ops->get_uptime(ctx, &ticks) != SWITCHD_OK || ticks < site->ticks ||
        readPort(ctx, port, &actual) != SWITCHD_OK || actual != expected) {
        fail(f, port, "identity, uptime or port changed before write");
        goto done;
    }
    if (!current_policy(ctx, &policy) || strcmp(policy.hash, site->policy.hash) ||
        !site_profile(ctx, &latest) ||
        memcmp(&latest.profile, &site->profile, sizeof(site->profile))) {
        fail(f, port, "authorization changed before write");
        goto done;
    }

    pthread_mutex_lock(&ctx->stateMutex);
    stop = ctx->terminate || !snapshot_ready(ctx, monotonic_msec());
    pthread_mutex_unlock(&ctx->stateMutex);
    if (stop) {
        fail(f, port, "terminating or snapshot expired");
        goto done;
    }

    site->ticks = ticks;
    ret = poe ? ops->set_port_poe(ctx, port, target) :
                ops->set_port_admin(ctx, port, target);
    if (ret != SWITCHD_OK) {
        readRet = readPort(ctx, port, &actual);
        snprintf(f->text, sizeof(f->text),
                 "SET failed or unverified, final %s %s, no retry",
                 poe ? "PoE" : "admin", readRet ? "unknown" :
                 actual ? "enabled" : "disabled");
    }

done:
    pthread_mutex_unlock(&ctx->driverMutex);
    (void)snapshot_refresh(ctx, SWITCH_POLL_PORTS | SWITCH_POLL_KPIS);
    return ret;
}

static bool cold_start(const SwitchdContext *ctx, const Site *site,
                       Finding *f) {

    const SiteState *s = &site->state;
    struct timespec age = {0};

    if (!ctx->snapshot.bootId[0] || site->ticks >= SITE_COLD_SEC * 100U) {
        return fail(f, 0, "outside the switch cold-start window");
    }
    /* A lab host and its loopback emulator boot independently. Physical
     * cNode power comes from this switch, so both must have just booted. */
    if (!site->emulator && (clock_gettime(CLOCK_BOOTTIME, &age) != 0 ||
        age.tv_sec < 0 || age.tv_sec >= SITE_COLD_SEC)) {
        return fail(f, 0, "outside the cNode cold-start window");
    }
    /* First commissioning needs no pre-existing file. The caller already
     * checked explicit opt-in, pinned identity, port map and saved states. */
    if (!s->exists) {
        return true;
    }
    if (!strcmp(s->boot, ctx->snapshot.bootId)) {
        return fail(f, s->port, "same cNode boot, no new cold start");
    }
    if (strcmp(s->result, "complete") || strcmp(s->revision, site->policy.hash)) {
        return fail(f, s->port, "cold start held by prior intent or policy change");
    }
    if (site->ticks >= s->ticks ||
        s->ticks >= UINT32_MAX - SITE_COLD_SEC * 100U) {
        return fail(f, 0, "cold start not established by switch uptime");
    }
    return true;
}

static void finish(SwitchdContext *ctx, Site *site, const char *result,
                   uint32_t port, const char *reason) {

    ctx->startup.finished = true;
    if (!site_store(ctx, site, result, port)) {
        report(ctx, site, "uncertain", port, "cannot persist final decision");
        return;
    }
    if (!strcmp(result, "complete") && site->ticks < SITE_COLD_SEC * 100U) {
        ctx->startup.checkpointMs = monotonic_msec() + 1000 +
            (SITE_COLD_SEC * 100U - site->ticks) * 10ULL;
    }
    report(ctx, site, result, port, reason);
}

/* A later cold boot can take longer than the first one. Save a single
 * uptime sample outside the startup window, never one per poll. */
static void checkpoint_uptime(SwitchdContext *ctx, Site *site) {

    SwitchdContext *view = NULL;
    const SiteState *state = &site->state;
    Finding f = {0};

    ctx->startup.checkpointMs = 0;
    if (!current_policy(ctx, &site->policy) || !load_site(ctx, site, &f) ||
        site->ticks < SITE_COLD_SEC * 100U || !state->exists ||
        strcmp(state->instance, ctx->snapshot.instanceId) ||
        strcmp(state->revision, site->policy.hash) ||
        strcmp(state->result, "complete")) {
        return;
    }
    view = snapshot_read(ctx);
    if (view && view->snapshot.info.fresh &&
        matches_identity(&view->info, &site->profile)) {
        (void)site_store(ctx, site, "complete", 0);
    }
    free(view);
}

static bool delivering(const SwitchPortState *p) {

    return p->adminUp && p->linkUp && p->poeEnabled && p->poeOperational;
}

static bool wait_for_port(SwitchdContext *ctx, Site *site,
                          SwitchdContext *view, Finding *f) {

    SwitchStartup *r = &ctx->startup;
    uint32_t port = r->waiting;
    SwitchPortState *p = switchd_get_port(view, port);
    uint64_t nowMs = monotonic_msec();
    uint64_t sampleMs = view->snapshot.ports.monoMs;
    uint64_t settleMs = (uint64_t)site->profile.settleSec * 1000;

    if (nowMs >= r->deadlineMs) {
        finish(ctx, site, "timeout", port, "PoE delivery or stable Ethernet link timeout");
        return false;
    }
    if (!p->poeEnabled) {
        fail(f, port, "PoE no longer enabled, leaving loads unchanged");
        return false;
    }
    if (!delivering(p)) {
        r->stableMs = 0;
        report(ctx, site, "waiting", port, "waiting for PoE delivery and link");
        return false;
    }
    /* Use the acquisition timestamp. Re-reading a cached sample cannot
     * establish a stable link, even if the polling thread was delayed. */
    if (!r->stableMs) {
        r->stableMs = nowMs;
    }
    if (sampleMs <= r->stableMs || sampleMs - r->stableMs < settleMs) {
        report(ctx, site, "waiting", port, "checking stable PoE and Ethernet link");
        return false;
    }

    r->completed |= 1U << (port - 3);
    r->waiting = 0;
    r->stableMs = 0;
    return true;
}

static void start_one(SwitchdContext *ctx, Site *site, uint32_t port,
                      Finding *f) {

    SwitchStartup *r = &ctx->startup;
    int ret = SWITCHD_OK;

    if (!site_store(ctx, site, "uncertain", port)) {
        fail(f, port, "cannot persist intent");
        return;
    }

    ret = change_port(ctx, site, port, true, true, false, f);
    if (ret != SWITCHD_OK) {
        finish(ctx, site, "uncertain", port, f->text);
        return;
    }

    r->waiting = port;
    r->ticks = site->ticks;
    snprintf(r->revision, sizeof(r->revision), "%s", site->policy.hash);
    snprintf(r->serial, sizeof(r->serial), "%s", site->profile.serial);
    r->deadlineMs = monotonic_msec() + (uint64_t)site->profile.timeoutSec * 1000;
    if (!site_store(ctx, site, "waiting", port)) {
        finish(ctx, site, "uncertain", port, "SET verified, state write failed");
        return;
    }
    report(ctx, site, "waiting", port, "PoE enabled, checking delivery");
}

static void advance(SwitchdContext *ctx, Site *site, Finding *f) {

    SwitchStartup *r = &ctx->startup;
    SwitchdContext *view = NULL;
    SwitchPortState *p = NULL;
    uint32_t i = 0;
    uint32_t next = 0;

    if (!load_site(ctx, site, f)) {
        return;
    }
    if (r->waiting && (strcmp(r->revision, site->policy.hash) ||
        strcmp(r->serial, site->profile.serial) || site->ticks < r->ticks ||
        !site->state.exists || strcmp(site->state.result, "waiting") ||
        strcmp(site->state.instance, ctx->snapshot.instanceId) ||
        site->state.port != r->waiting)) {
        fail(f, r->waiting, "switch, policy or recorded intent changed");
        return;
    }
    /* Use a fresh profile and power budget at both decision points.
     * Ordinary polls cover the intervening wait and monitor link loss. */
    if ((!r->waiting && site->ticks < SITE_COLD_SEC * 100U) ||
        (r->waiting && r->stableMs &&
         monotonic_msec() >= r->stableMs +
                             (uint64_t)site->profile.settleSec * 1000)) {
        (void)snapshot_refresh(ctx, SWITCH_POLL_ALL);
    }
    view = snapshot_read(ctx);
    if (!view || !check_ports(view, site, true, f)) {
        if (!view) {
            fail(f, 0, "cannot read switch snapshot");
        }
        goto done;
    }
    for (i = 3; i <= 4; i++) {
        p = switchd_get_port(view, i);
        if (site->policy.ports[i - 1].desiredOn &&
            !site->policy.ports[i - 1].nodeId[0]) {
            fail(f, i, "expected radio node_id required");
            goto done;
        }
        if (site->policy.ports[i - 1].desiredOn && held(site, i)) {
            fail(f, i, "maintenance, energy or manual hold");
            goto done;
        }
        if (r->completed & (1U << (i - 3))) {
            if (!delivering(p)) {
                fail(f, i, "previous radio lost delivery or Ethernet link");
                goto done;
            }
        } else if (r->waiting != i && (p->poeEnabled || p->poeOperational)) {
            if (!r->waiting && !r->completed) {
                /* Never reinterpret a later shutdown as this daemon's
                 * permission to start a radio it found running. */
                r->finished = true;
                report(ctx, site, "held", i,
                       "radio already powered, preserving runtime state");
            } else {
                fail(f, i, "unexpected radio power during startup");
            }
            goto done;
        }
    }
    if (r->waiting) {
        if (!wait_for_port(ctx, site, view, f)) {
            goto done;
        }
    } else if (!cold_start(ctx, site, f)) {
        goto done;
    }

    for (i = 3; i <= 4; i++) {
        if (site->policy.ports[i - 1].desiredOn &&
            !(r->completed & (1U << (i - 3)))) {
            next = i;
            break;
        }
    }
    if (!next) {
        finish(ctx, site, "complete", 0, "requested ports have stable PoE and Ethernet link");
    } else if (headroom(view, site, next, f)) {
        start_one(ctx, site, next, f);
    }
done:
    free(view);
}

void reconcile_tick(SwitchdContext *ctx) {

    Site site = {0};
    SwitchStartup *r = &ctx->startup;
    Finding f = {0};
    uint64_t nowMs = monotonic_msec();
    bool active = false;

    if (pthread_mutex_trylock(&ctx->opMutex) != 0) {
        return;
    }
    if (r->finished && r->checkpointMs && nowMs >= r->checkpointMs) {
        checkpoint_uptime(ctx, &site);
    }
    if (r->finished || nowMs < r->retryMs) {
        goto done;
    }
    active = r->waiting || r->completed;
    if (!current_policy(ctx, &site.policy)) {
        fail(&f, 0, "policy missing, invalid or stale");
    } else if (!site.policy.startupEnabled ||
               !(site.policy.ports[2].desiredOn || site.policy.ports[3].desiredOn)) {
        if (active) {
            fail(&f, r->waiting, "policy disabled during startup");
        } else {
            report(ctx, &site, "disabled", 0, "no startup request");
            goto done;
        }
    } else {
        advance(ctx, &site, &f);
    }
    if (r->finished) {
        goto done;
    }
    if (f.text[0]) {
        if (active) {
            r->finished = true;
            if (site.state.exists &&
                !strcmp(site.state.instance, ctx->snapshot.instanceId) &&
                !strcmp(site.state.result, "waiting") &&
                !strcmp(r->revision, site.policy.hash) &&
                !strcmp(r->serial, site.profile.serial)) {
                finish(ctx, &site, "held", f.port, f.text);
                goto done;
            }
        }
        report(ctx, &site, "held", f.port, f.text);
        r->backoff = r->backoff ? r->backoff * 2 : 1;
        if (r->backoff > 30) {
            r->backoff = 30;
        }
        r->retryMs = nowMs + (uint64_t)r->backoff * 1000;
    } else {
        r->backoff = 0;
        r->retryMs = 0;
    }
done:
    pthread_mutex_unlock(&ctx->opMutex);
}

static int cycle_restore(SwitchdContext *ctx, Site *site, uint32_t port,
                         int offMs, Finding *f) {

    struct timespec delay = {.tv_sec = offMs / 1000,
                             .tv_nsec = (offMs % 1000) * 1000000L};
    SwitchdContext *view = NULL;
    int ret = SWITCHD_ERR_STATE;

    while (nanosleep(&delay, &delay) != 0) {
        if (errno != EINTR) {
            fail(f, port, "cycle delay interrupted, last verified off");
            return SWITCHD_ERR_IO;
        }
    }
    (void)snapshot_refresh(ctx, SWITCH_POLL_ALL);
    view = snapshot_read(ctx);
    if (view && check_ports(view, site, false, f) &&
        ((port != 3 && port != 4) || headroom(view, site, port, f))) {
        ret = change_port(ctx, site, port, true, true, false, f);
    }
    if (!view) {
        fail(f, port, "snapshot unavailable, last verified off");
    }
    free(view);
    return ret;
}

/* The caller owns opMutex. Record off intent before changing the load.
 * A deliberate manual PoE-on clears a prior manual shutdown for that port. */
int reconcile_manual(SwitchdContext *ctx, uint32_t portId,
                     SwitchPolicyAction action, int offMs, int64_t cycleId,
                     char *detail, size_t size) {

    Site site = {0};
    Finding f = {0};
    SwitchdContext *view = NULL;
    SwitchPortState *p = NULL;
    bool cycle = action == SWITCH_POLICY_ACTION_POE_CYCLE;
    bool poe = cycle || action == SWITCH_POLICY_ACTION_POE_ON ||
               action == SWITCH_POLICY_ACTION_POE_OFF;
    bool target = action == SWITCH_POLICY_ACTION_POE_ON ||
                  action == SWITCH_POLICY_ACTION_ADMIN_UP;
    bool radio = portId == 3 || portId == 4;
    bool current = false;
    uint32_t bit = radio ? 1U << (portId - 3) : 0;
    int ret = SWITCHD_OK;

    pthread_mutex_lock(&ctx->policyMutex);
    ret = policy_check_action(ctx, portId, action,
                              SWITCHD_POLICY_SOURCE_SITE_CONTROLLER,
                              detail, size);
    site.policy = ctx->policy;
    pthread_mutex_unlock(&ctx->policyMutex);
    if (ret != SWITCHD_OK) {
        return ret;
    }
    if (cycle && (offMs < 100 || offMs > 30000 || cycleId <= 0)) {
        snprintf(detail, size, "invalid cycle duration or request_id");
        return SWITCHD_ERR_INVAL;
    }
    if (!load_site(ctx, &site, &f)) {
        snprintf(detail, size, "%s", f.text);
        return SWITCHD_ERR_STATE;
    }
    if (cycle && cycleId <= site.state.lastCycle) {
        snprintf(detail, size, "request_id already consumed");
        return SWITCHD_ERR_BUSY;
    }

    (void)snapshot_refresh(ctx, SWITCH_POLL_ALL);
    view = snapshot_read(ctx);
    if (!view || !check_ports(view, &site, false, &f)) {
        snprintf(detail, size, "%s", view ? f.text : "snapshot unavailable");
        free(view);
        return SWITCHD_ERR_STATE;
    }
    p = switchd_get_port(view, portId);
    current = poe ? p->poeEnabled : p->adminUp;
    if (cycle && (!current || (site.state.holds & bit))) {
        fail(&f, portId, "cycle requires enabled port without a hold");
    } else if (radio && poe && (cycle || (target && !current))) {
        if (!p->adminUp) {
            fail(&f, portId, "radio Ethernet disabled");
        } else if (!cycle) {
            (void)headroom(view, &site, portId, &f);
        }
    }
    free(view);
    if (f.text[0]) {
        snprintf(detail, size, "%s", f.text);
        return SWITCHD_ERR_STATE;
    }

    if (!target) {
        site.state.holds |= bit;
    }
    if (cycle) {
        site.state.lastCycle = cycleId;
    }
    if (!site_store(ctx, &site, "uncertain", portId)) {
        snprintf(detail, size, "cannot persist command intent");
        return SWITCHD_ERR_IO;
    }
    if (current != target) {
        ret = change_port(ctx, &site, portId, poe, target, current, &f);
    }
    if (ret == SWITCHD_OK && cycle) {
        ret = cycle_restore(ctx, &site, portId, offMs, &f);
    }

    if (ret == SWITCHD_OK && poe && (cycle || target)) {
        site.state.holds &= ~bit;
    }
    snprintf(detail, size, "%s", ret == SWITCHD_OK ?
             (current == target ? "already in requested state" :
              "administrative setting verified") : f.text);
    if (ret == SWITCHD_OK && !site_store(ctx, &site, "manual", portId)) {
        ret = SWITCHD_ERR_IO;
        snprintf(detail, size, "setting verified, decision record failed");
    }
    ctx->startup.finished = true;
    ctx->startup.checkpointMs = 0;
    report(ctx, &site, ret == SWITCHD_OK ? "manual" : "uncertain",
           portId, detail);
    return ret;
}

static JsonObj *observed(const SwitchPortState *p, uint32_t field, bool on) {

    if (!p || !(p->quality.valid & field)) {
        return json_null();
    }
    return json_boolean(on);
}

static void add_observation(SwitchdContext *view, JsonObj *row,
                            const SiteProfile *profile) {

    uint32_t id = (uint32_t)json_integer_value(json_object_get(row, "port"));
    SwitchPortState *p = switchd_get_port(view, id);
    JsonObj *expected = json_object();
    JsonObj *actual = json_object();

    if (profile && id >= 1 && id <= SITE_PORTS) {
        json_object_set_new(expected, "name", json_string(profile->names[id - 1]));
    }
    if (id == 1 || id == 3 || id == 4 || id >= 8) {
        json_object_set_new(expected, "admin_up", json_boolean(id <= 8));
    }
    if (id <= 8) {
        json_object_set_new(expected, "poe_enabled", json_boolean(id == 1));
    }
    if (p) {
        json_object_set_new(actual, "name", (p->quality.valid & SWITCH_PORT_NAME) ?
                            json_string(p->name) : json_null());
        json_object_set_new(actual, "admin_up",
                            observed(p, SWITCH_PORT_ADMIN, p->adminUp));
        json_object_set_new(actual, "link_up",
                            observed(p, SWITCH_PORT_LINK, p->linkUp));
        if (id <= 8) {
            json_object_set_new(actual, "poe_enabled",
                                observed(p, SWITCH_PORT_POE_ADMIN, p->poeEnabled));
            json_object_set_new(actual, "poe_delivering",
                                observed(p, SWITCH_PORT_POE_OPER, p->poeOperational));
        }
    }
    json_object_set_new(row, "expected_cold", expected);
    json_object_set_new(row, "observed", actual);
}

void reconcile_status(SwitchdContext *ctx, JsonObj *root) {

    SwitchDecision d = {0};
    Site site = {0};
    SwitchdContext *view = snapshot_read(ctx);
    SiteState *s = &site.state;
    const char *siteId = json_string_value(json_object_get(root, "site_id"));
    bool pinned = false;
    JsonObj *rows = json_object_get(root, "ports");
    JsonObj *row = NULL;
    JsonObj *status = NULL;
    size_t i = 0;

    if (!view) {
        return;
    }
    pthread_mutex_lock(&ctx->stateMutex);
    d = ctx->decision;
    pthread_mutex_unlock(&ctx->stateMutex);

    status = json_pack("{s:s,s:s,s:s,s:s,s:s,s:i,s:I,s:i,s:I}",
                       "instance_id", view->snapshot.instanceId,
                       "revision", d.revision, "serial", d.serial,
                       "result", *d.result ? d.result : "pending",
                       "reason", d.reason,
                       "port", (int)d.port, "uptime_ticks", (json_int_t)d.ticks,
                       "holds", (int)d.holds, "last_cycle", (json_int_t)d.lastCycle);
    /* GET reads local diagnostics only. Do not probe or reconcile here. */
    if (siteId && json_is_true(json_object_get(root, "current"))) {
        snprintf(site.policy.siteId, sizeof(site.policy.siteId), "%s", siteId);
        pinned = site_profile(ctx, &site);
    }
    json_object_set_new(root, "profile_valid", json_boolean(pinned));
    json_object_set_new(root, "identity_match",
                        json_boolean(pinned && view->snapshot.info.fresh &&
                                     matches_identity(&view->info, &site.profile)));
    if (pinned && site_load(&site) && s->exists) {
        json_object_set_new(root, "last_decision",
                            json_pack("{s:s,s:s,s:i,s:i,s:I}",
                                      "result", s->result, "revision", s->revision,
                                      "port", (int)s->port, "holds", (int)s->holds,
                                      "last_cycle", (json_int_t)s->lastCycle));
    } else {
        json_object_set_new(root, "last_decision", json_null());
    }
    json_object_set_new(root, "reconcile", status);
    json_object_set(root, "revision", json_object_get(root, "hash"));
    json_array_foreach(rows, i, row) {
        add_observation(view, row, pinned ? &site.profile : NULL);
    }
    free(view);
}
