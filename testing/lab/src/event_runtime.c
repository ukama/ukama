/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "event.h"
#include "update_lab.h"
#include "log.h"
#include "selector.h"
#include "util.h"
#include "runtime_hardware.h"
#include "hardware_observe.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define NODE_CONNECTIVITY_WAIT_DEFAULT_SEC 180u
#define NODE_CONNECTIVITY_WAIT_MAX_SEC     900u
#define NODE_CONNECTIVITY_POLL_DEFAULT_SEC 2u
#define NODE_CONNECTIVITY_POLL_MAX_SEC     30u

static int site_node_selection(const world_t *world,
                               const site_t *site,
                               selector_result_t *nodes,
                               ulab_error_t *err);

static int event_state_enabled(const event_spec_t *event, int *enabled,
                               ulab_error_t *err) {
    if (ulab_streq(event->status, "on") ||
        ulab_streq(event->status, "active") ||
        ulab_streq(event->status, "enabled") ||
        ulab_streq(event->status, "true")) {
        *enabled = 1;
        return ULAB_OK;
    }

    if (ulab_streq(event->status, "off") ||
        ulab_streq(event->status, "inactive") ||
        ulab_streq(event->status, "disabled") ||
        ulab_streq(event->status, "false")) {
        *enabled = 0;
        return ULAB_OK;
    }

    snprintf(err->msg, sizeof(err->msg), "%s invalid state: %s",
             scenario_event_name(event->type), event->status);
    return ULAB_ERR;
}

static int event_wait_ues_attached(event_ctx_t *ctx,
                                    const event_spec_t *event,
                                    ulab_error_t *err) {
    selector_result_t res;
    const char *current;
    char *previous;
    char timeout[32];
    int rc;

    previous = NULL;
    if (event->amount_mb > 300) {
        snprintf(err->msg, sizeof(err->msg),
                 "UE attach wait exceeds 300 seconds");
        return ULAB_ERR;
    }

    if (event->amount_mb > 0) {
        current = getenv("ULAB_UE_ATTACH_TIMEOUT");
        if (current != NULL) {
            previous = strdup(current);
            if (previous == NULL) {
                snprintf(err->msg, sizeof(err->msg),
                         "failed to save UE attach timeout");
                return ULAB_ERR;
            }
        }

        snprintf(timeout, sizeof(timeout), "%llu",
                 (unsigned long long)event->amount_mb);
        if (setenv("ULAB_UE_ATTACH_TIMEOUT", timeout, 1) != 0) {
            free(previous);
            snprintf(err->msg, sizeof(err->msg),
                     "failed to set UE attach timeout");
            return ULAB_ERR;
        }
    }

    rc = selector_resolve_ues(ctx->world, &event->ues, &res, err);
    if (rc == ULAB_OK) {
        rc = runtime_wait_ues_attached(ctx->runtime,
                                       ctx->world,
                                       &res,
                                       err);
    }
    selector_result_free(&res);

    if (event->amount_mb > 0) {
        if (previous != NULL) {
            setenv("ULAB_UE_ATTACH_TIMEOUT", previous, 1);
        } else {
            unsetenv("ULAB_UE_ATTACH_TIMEOUT");
        }
    }
    free(previous);

    return rc;
}

static int event_wait_ues_detached(event_ctx_t *ctx,
                                    const event_spec_t *event,
                                    ulab_error_t *err) {
    selector_result_t res;
    const char *current;
    char *previous;
    char timeout[32];
    int rc;

    previous = NULL;
    if (event->amount_mb > 300) {
        snprintf(err->msg, sizeof(err->msg),
                 "UE detach wait exceeds 300 seconds");
        return ULAB_ERR;
    }

    if (event->amount_mb > 0) {
        current = getenv("ULAB_UE_DETACH_TIMEOUT");
        if (current != NULL) {
            previous = strdup(current);
            if (previous == NULL) {
                snprintf(err->msg, sizeof(err->msg),
                         "failed to save UE detach timeout");
                return ULAB_ERR;
            }
        }

        snprintf(timeout, sizeof(timeout), "%llu",
                 (unsigned long long)event->amount_mb);
        if (setenv("ULAB_UE_DETACH_TIMEOUT", timeout, 1) != 0) {
            free(previous);
            snprintf(err->msg, sizeof(err->msg),
                     "failed to set UE detach timeout");
            return ULAB_ERR;
        }
    }

    rc = selector_resolve_ues(ctx->world, &event->ues, &res, err);
    if (rc == ULAB_OK) {
        rc = runtime_wait_ues_detached(ctx->runtime,
                                       ctx->world,
                                       &res,
                                       err);
    }
    selector_result_free(&res);

    if (event->amount_mb > 0) {
        if (previous != NULL) {
            setenv("ULAB_UE_DETACH_TIMEOUT", previous, 1);
        } else {
            unsetenv("ULAB_UE_DETACH_TIMEOUT");
        }
    }
    free(previous);

    return rc;
}

static int event_wait_ue_sessions(event_ctx_t *ctx,
                                  const event_spec_t *event,
                                  ulab_error_t *err) {
    selector_result_t res;
    ulab_error_t verify_err;
    unsigned int timeout;
    unsigned int elapsed;
    unsigned int poll;
    size_t i;
    int rc;

    memset(&res, 0, sizeof(res));
    timeout = event->amount_mb > 0 ?
              (unsigned int)event->amount_mb : 90u;
    if (timeout > 300) {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_ue_sessions exceeds 300 seconds");
        return ULAB_ERR;
    }

    rc = selector_resolve_ues(ctx->world, &event->ues, &res, err);
    if (rc != ULAB_OK) {
        return rc;
    }
    if (res.count == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_ue_sessions selected no UEs");
        selector_result_free(&res);
        return ULAB_ERR;
    }

    poll = 3u;
    elapsed = 0;
    for (;;) {
        memset(&verify_err, 0, sizeof(verify_err));
        rc = runtime_verify_ue_sessions(ctx->runtime, ctx->world,
                                        &res, &verify_err);
        if (rc == ULAB_OK) {
            for (i = 0; i < res.count; i++) {
                ctx->world->ues[res.idx[i]].attached = 1;
            }
            selector_result_free(&res);
            return ULAB_OK;
        }

        if (elapsed >= timeout) {
            snprintf(err->msg, sizeof(err->msg),
                     "UE sessions not healthy after %u seconds: %.700s",
                     timeout, verify_err.msg);
            selector_result_free(&res);
            return ULAB_ERR;
        }

        sleep(poll);
        elapsed = timeout - elapsed < poll ? timeout : elapsed + poll;
    }
}

static unsigned int cdr_wait_seconds(const event_spec_t *event) {
    const char *value;
    char *end;
    unsigned long seconds;

    if (event != NULL && event->amount_mb > 0) {
        return event->amount_mb > 300 ? 300u : (unsigned int)event->amount_mb;
    }

    value = getenv("ULAB_CDR_WAIT_SEC");
    if (value == NULL || value[0] == '\0') {
        return 60u;
    }

    end = NULL;
    seconds = strtoul(value, &end, 10);
    if (end == value || *end != '\0' || seconds > 300) {
        return 60u;
    }

    return (unsigned int)seconds;
}

static int event_finalize_ue_sessions(event_ctx_t *ctx,
                                      const event_spec_t *event,
                                      ulab_error_t *err) {
    selector_result_t res;
    unsigned int wait_sec;
    int rc;

    memset(&res, 0, sizeof(res));
    rc = selector_resolve_ues(ctx->world, &event->ues, &res, err);
    if (rc != ULAB_OK) {
        return rc;
    }

    if (res.count == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "finalize_ue_sessions selected no UEs");
        selector_result_free(&res);
        return ULAB_ERR;
    }

    ulab_status("UE", "detach %zu session(s)", res.count);
    rc = runtime_detach_selected_ues(ctx->runtime, ctx->world, &res, err);
    if (rc != ULAB_OK) {
        selector_result_free(&res);
        return rc;
    }

    wait_sec = cdr_wait_seconds(event);
    if (wait_sec > 0) {
        ulab_status("CDR", "wait %u sec for finalized session(s)", wait_sec);
        sleep(wait_sec);
    }

    rc = runtime_collect_cdr_diagnostics(ctx->runtime, ctx->world, err);
    if (rc == ULAB_OK) {
        if (!runtime_is_hardware(ctx->runtime))
            ulab_status("UE", "stop %zu finalized UE container(s)", res.count);
        rc = runtime_cleanup_selected_ues(ctx->runtime, ctx->world,
                                          &res, err);
    }

    selector_result_free(&res);
    return rc;
}

static int event_restart_nodes(event_ctx_t *ctx,
                               const event_spec_t *event,
                               ulab_error_t *err) {
    selector_result_t res;
    size_t i;

    if (selector_resolve_nodes(ctx->world, &event->nodes, &res, err)) {
        return ULAB_ERR;
    }

    for (i = 0; i < res.count; i++) {
        node_t *node;
        selector_result_t selected;

        node = &ctx->world->nodes[res.idx[i]];
        if (bff_restart_node(ctx->bff, node, err)) {
            selector_result_free(&res);
            return ULAB_ERR;
        }

        if (runtime_failure_control_enabled(ctx->runtime,
                                            "node_restart")) {
            selected.idx = &res.idx[i];
            selected.count = 1;
            if (runtime_hold_nodes(ctx->runtime, ctx->world, &selected,
                                   "node_restart", err)) {
                selector_result_free(&res);
                return ULAB_ERR;
            }
        }
    }

    selector_result_free(&res);
    return ULAB_OK;
}

static unsigned int node_connectivity_poll_seconds(void) {
    const char *value;
    uint32_t seconds;

    value = getenv("ULAB_NODE_CONNECTIVITY_POLL_SEC");
    if (value == NULL || value[0] == '\0' ||
        ulab_parse_u32(value, &seconds) != ULAB_OK || seconds == 0) {
        return NODE_CONNECTIVITY_POLL_DEFAULT_SEC;
    }

    if (seconds > NODE_CONNECTIVITY_POLL_MAX_SEC) {
        return NODE_CONNECTIVITY_POLL_MAX_SEC;
    }

    return seconds;
}

static int event_wait_node_connectivity(event_ctx_t *ctx,
                                        const event_spec_t *event,
                                        ulab_error_t *err) {
    selector_result_t res;
    bff_node_status_t status;
    ulab_error_t query_err;
    unsigned char *matched;
    unsigned int timeout;
    unsigned int poll;
    unsigned int elapsed;
    size_t matched_count;
    size_t i;
    char last_node[ULAB_MAX_ID];
    char last_connectivity[ULAB_MAX_REF];
    char last_state[ULAB_MAX_REF];
    char last_error[ULAB_MAX_ERR];

    memset(&res, 0, sizeof(res));
    memset(last_node, 0, sizeof(last_node));
    memset(last_connectivity, 0, sizeof(last_connectivity));
    memset(last_state, 0, sizeof(last_state));
    memset(last_error, 0, sizeof(last_error));

    if (event->status[0] == '\0') {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_node_connectivity requires connectivity");
        return ULAB_ERR;
    }

    if (selector_resolve_nodes(ctx->world, &event->nodes, &res, err)) {
        return ULAB_ERR;
    }

    if (res.count == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_node_connectivity selected no nodes");
        selector_result_free(&res);
        return ULAB_ERR;
    }

    timeout = event->amount_mb > 0 ?
              (unsigned int)event->amount_mb :
              NODE_CONNECTIVITY_WAIT_DEFAULT_SEC;
    if (timeout > NODE_CONNECTIVITY_WAIT_MAX_SEC) {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_node_connectivity exceeds %u seconds",
                 NODE_CONNECTIVITY_WAIT_MAX_SEC);
        selector_result_free(&res);
        return ULAB_ERR;
    }

    matched = calloc(res.count, sizeof(*matched));
    if (matched == NULL) {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_node_connectivity allocation failed");
        selector_result_free(&res);
        return ULAB_ERR;
    }

    poll = node_connectivity_poll_seconds();
    elapsed = 0;
    matched_count = 0;

    ulab_status("NODE",
                "wait BFF connectivity=%s nodes=%zu timeout=%us",
                event->status, res.count, timeout);

    for (;;) {
        for (i = 0; i < res.count; i++) {
            node_t *node;

            if (matched[i]) {
                continue;
            }

            node = &ctx->world->nodes[res.idx[i]];
            memset(&status, 0, sizeof(status));
            memset(&query_err, 0, sizeof(query_err));

            ulab_copy(last_node, sizeof(last_node), node->bff_id);
            if (bff_get_node_status(ctx->bff, node, &status,
                                    &query_err)) {
                ulab_copy(last_error, sizeof(last_error), query_err.msg);
                continue;
            }

            last_error[0] = '\0';
            ulab_copy(last_connectivity, sizeof(last_connectivity),
                      status.connectivity);
            ulab_copy(last_state, sizeof(last_state), status.state);

            if (strcasecmp(status.connectivity, event->status) == 0) {
                matched[i] = 1;
                matched_count++;
                ulab_status("NODE",
                            "%s connectivity=%s state=%s",
                            node->bff_id, status.connectivity,
                            status.state);
            }
        }

        if (matched_count == res.count) {
            free(matched);
            selector_result_free(&res);
            return ULAB_OK;
        }

        if (elapsed >= timeout) {
            break;
        }

        sleep(poll);
        if (timeout - elapsed < poll) {
            elapsed = timeout;
        } else {
            elapsed += poll;
        }
    }

    if (last_error[0] != '\0') {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_node_connectivity expected=%.64s "
                 "matched=%zu/%zu node=%.192s timeout=%us "
                 "error=%.512s",
                 event->status, matched_count, res.count, last_node,
                 timeout, last_error);
    } else {
        snprintf(err->msg, sizeof(err->msg),
                 "wait_node_connectivity expected=%.64s "
                 "matched=%zu/%zu node=%.192s connectivity=%.64s "
                 "state=%.64s timeout=%us",
                 event->status, matched_count, res.count, last_node,
                 last_connectivity, last_state, timeout);
    }

    free(matched);
    selector_result_free(&res);
    return ULAB_ERR;
}

static int selector_result_add_unique(selector_result_t *res,
                                      size_t idx) {
    size_t *next;
    size_t i;

    for (i = 0; i < res->count; i++) {
        if (res->idx[i] == idx) {
            return ULAB_OK;
        }
    }

    next = realloc(res->idx, (res->count + 1) * sizeof(*next));
    if (next == NULL) {
        return ULAB_ERR;
    }
    res->idx = next;
    res->idx[res->count++] = idx;
    return ULAB_OK;
}

static int event_resolve_sites(event_ctx_t *ctx,
                               const event_spec_t *event,
                               selector_result_t *sites,
                               ulab_error_t *err) {
    selector_result_t nodes;
    size_t i;
    size_t j;

    memset(sites, 0, sizeof(*sites));
    if (event->sites.kind != SEL_NONE) {
        return selector_resolve_sites(ctx->world, &event->sites,
                                      sites, err);
    }

    if (event->nodes.kind == SEL_NONE) {
        snprintf(err->msg, sizeof(err->msg),
                 "%s requires a site selector",
                 scenario_event_name(event->type));
        return ULAB_ERR;
    }

    memset(&nodes, 0, sizeof(nodes));
    if (selector_resolve_nodes(ctx->world, &event->nodes, &nodes, err)) {
        return ULAB_ERR;
    }

    for (i = 0; i < nodes.count; i++) {
        const node_t *node;
        int found;

        node = &ctx->world->nodes[nodes.idx[i]];
        found = 0;
        for (j = 0; j < ctx->world->site_count; j++) {
            if (!ulab_streq(ctx->world->sites[j].ref, node->site_ref)) {
                continue;
            }
            if (selector_result_add_unique(sites, j)) {
                selector_result_free(&nodes);
                selector_result_free(sites);
                snprintf(err->msg, sizeof(err->msg),
                         "failed to collect selected sites");
                return ULAB_ERR;
            }
            found = 1;
            break;
        }
        if (!found) {
            selector_result_free(&nodes);
            selector_result_free(sites);
            snprintf(err->msg, sizeof(err->msg),
                     "node %.128s has unknown site %.128s",
                     node->ref, node->site_ref);
            return ULAB_ERR;
        }
    }

    selector_result_free(&nodes);
    return ULAB_OK;
}

static int event_restart_site(event_ctx_t *ctx,
                              const event_spec_t *event,
                              ulab_error_t *err) {
    selector_result_t sites;
    size_t i;

    if (event_resolve_sites(ctx, event, &sites, err)) {
        return ULAB_ERR;
    }
    if (sites.count == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "restart_site selected no sites");
        selector_result_free(&sites);
        return ULAB_ERR;
    }

    for (i = 0; i < sites.count; i++) {
        site_t *site;
        network_t *network;

        site = &ctx->world->sites[sites.idx[i]];
        network = world_network_by_ref(ctx->world, site->network_ref);
        if (network == NULL) {
            snprintf(err->msg, sizeof(err->msg),
                     "restart_site unknown network %.128s for site %.128s",
                     site->network_ref, site->ref);
            selector_result_free(&sites);
            return ULAB_ERR;
        }

        ulab_status("SITE", "restart site=%s network=%s",
                    site->bff_id, network->bff_id);
        if (bff_restart_site(ctx->bff, site, network, err)) {
            selector_result_free(&sites);
            return ULAB_ERR;
        }

        if (runtime_failure_control_enabled(ctx->runtime,
                                            "site_restart")) {
            selector_result_t nodes;
            size_t j;
            size_t kept;

            memset(&nodes, 0, sizeof(nodes));
            if (site_node_selection(ctx->world, site, &nodes, err)) {
                selector_result_free(&sites);
                return ULAB_ERR;
            }
            /* A site restart never restarts or holds the controller. */
            kept = 0;
            for (j = 0; j < nodes.count; j++) {
                const node_t *node;

                node = &ctx->world->nodes[nodes.idx[j]];
                if (ulab_streq(node->type, ULAB_NODE_TOWER) ||
                    ulab_streq(node->type, ULAB_NODE_AMPLIFIER)) {
                    nodes.idx[kept++] = nodes.idx[j];
                }
            }
            nodes.count = kept;
            if (runtime_hold_nodes(ctx->runtime, ctx->world, &nodes,
                                   "site_restart", err)) {
                selector_result_free(&nodes);
                selector_result_free(&sites);
                return ULAB_ERR;
            }
            selector_result_free(&nodes);
        }
    }

    selector_result_free(&sites);
    return ULAB_OK;
}

static int event_toggle_internet_switch(event_ctx_t *ctx,
                                        const event_spec_t *event,
                                        ulab_error_t *err) {
    selector_result_t sites;
    size_t i;
    int enabled;

    if (!event->has_port || event->port == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "toggle_internet_switch requires port > 0");
        return ULAB_ERR;
    }
    if (event_state_enabled(event, &enabled, err)) {
        return ULAB_ERR;
    }
    if (event_resolve_sites(ctx, event, &sites, err)) {
        return ULAB_ERR;
    }
    if (sites.count == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "toggle_internet_switch selected no sites");
        selector_result_free(&sites);
        return ULAB_ERR;
    }

    for (i = 0; i < sites.count; i++) {
        site_t *site;

        site = &ctx->world->sites[sites.idx[i]];
        if (bff_toggle_internet_switch(ctx->bff, site, event->port,
                                       enabled, err)) {
            selector_result_free(&sites);
            return ULAB_ERR;
        }
    }

    selector_result_free(&sites);
    return ULAB_OK;
}


static int site_node_selection(const world_t *world,
                               const site_t *site,
                               selector_result_t *nodes,
                               ulab_error_t *err) {
    size_t i;
    size_t count;

    memset(nodes, 0, sizeof(*nodes));
    count = 0;
    for (i = 0; i < world->node_count; i++) {
        if (ulab_streq(world->nodes[i].site_ref, site->ref)) {
            count++;
        }
    }
    if (count == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "site %.96s has no nodes", site->ref);
        return ULAB_ERR;
    }
    nodes->idx = calloc(count, sizeof(size_t));
    if (nodes->idx == NULL) {
        snprintf(err->msg, sizeof(err->msg),
                 "out of memory selecting site nodes");
        return ULAB_ERR;
    }
    for (i = 0; i < world->node_count; i++) {
        if (ulab_streq(world->nodes[i].site_ref, site->ref)) {
            nodes->idx[nodes->count++] = i;
        }
    }
    return ULAB_OK;
}

static int event_configure_sites(event_ctx_t *ctx,
                                 const event_spec_t *event,
                                 ulab_error_t *err) {
    selector_result_t sites;
    size_t i;

    memset(&sites, 0, sizeof(sites));
    if (selector_resolve_sites(ctx->world, &event->sites, &sites, err)) {
        return ULAB_ERR;
    }
    for (i = 0; i < sites.count; i++) {
        site_t *site;
        network_t *network;
        selector_result_t nodes;

        site = &ctx->world->sites[sites.idx[i]];
        network = world_network_by_ref(ctx->world, site->network_ref);
        if (network == NULL || network->bff_id[0] == '\0') {
            snprintf(err->msg, sizeof(err->msg),
                     "site %.96s has no configured network", site->ref);
            selector_result_free(&sites);
            return ULAB_ERR;
        }
        if (site->bff_id[0] != '\0') {
            snprintf(err->msg, sizeof(err->msg),
                     "site %.96s is already configured", site->ref);
            selector_result_free(&sites);
            return ULAB_ERR;
        }
        if (bff_wait_site_anchor_online(ctx->bff, site, err)) {
            selector_result_free(&sites);
            return ULAB_ERR;
        }
        memset(&nodes, 0, sizeof(nodes));
        if (ulab_streq(event->status, "hold")) {
            if (site_node_selection(ctx->world, site, &nodes, err) ||
                runtime_disconnect_nodes(ctx->runtime, ctx->world,
                                         &nodes, err)) {
                selector_result_free(&nodes);
                selector_result_free(&sites);
                return ULAB_ERR;
            }
            selector_result_free(&nodes);
        }
        ulab_status("SITE", "configure %s state=%s", site->ref,
                    event->status[0] ? event->status : "ready");
        if (bff_add_site(ctx->bff, site, network, err)) {
            selector_result_free(&sites);
            return ULAB_ERR;
        }
    }
    selector_result_free(&sites);
    return ULAB_OK;
}

static int event_failure_control(event_ctx_t *ctx,
                                 const event_spec_t *event,
                                 ulab_error_t *err) {
    int enabled;

    if (event->target[0] == '\0') {
        snprintf(err->msg, sizeof(err->msg),
                 "failure_control requires target");
        return ULAB_ERR;
    }
    if (event_state_enabled(event, &enabled, err)) {
        return ULAB_ERR;
    }

    return runtime_set_failure_control(ctx->runtime, event->target,
                                       enabled, err);
}

static int event_software_update(event_ctx_t *ctx,
                                 const event_spec_t *event,
                                 ulab_error_t *err) {
    selector_result_t res;
    size_t i;

    memset(&res, 0, sizeof(res));

    if (event->app[0] == '\0' || event->tag[0] == '\0') {
        snprintf(err->msg, sizeof(err->msg),
                 "software_update requires app and tag");
        return ULAB_ERR;
    }

    if (selector_resolve_nodes(ctx->world, &event->nodes, &res, err)) {
        return ULAB_ERR;
    }

    if (res.count == 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "software_update selected no nodes");
        selector_result_free(&res);
        return ULAB_ERR;
    }

    for (i = 0; i < res.count; i++) {
        node_t *node;

        node = &ctx->world->nodes[res.idx[i]];
        ulab_status("SOFTWARE", "update node=%s app=%s tag=%s",
                    node->bff_id, event->app, event->tag);

        if (update_observe(ctx->runtime, node, event, "before", err) ||
            bff_update_software(ctx->bff, node, event->app, event->tag, err) ||
            update_observe(ctx->runtime, node, event, "after", err)) {
            selector_result_free(&res);
            return ULAB_ERR;
        }

        if (runtime_failure_control_enabled(ctx->runtime,
                                            "software_timeout")) {
            selector_result_t selected;

            selected.idx = &res.idx[i];
            selected.count = 1;
            if (runtime_hold_nodes(ctx->runtime, ctx->world, &selected,
                                   "software_timeout", err)) {
                selector_result_free(&res);
                return ULAB_ERR;
            }
        }
    }

    selector_result_free(&res);
    return ULAB_OK;
}

static int service_retry_time(uint64_t *milliseconds, ulab_error_t *err) {
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        snprintf(err->msg, sizeof(err->msg),
                 "toggleService cannot read retry clock: %s", strerror(errno));
        return ULAB_ERR;
    }
    *milliseconds = (uint64_t)now.tv_sec * 1000 +
                    (uint64_t)now.tv_nsec / 1000000;
    return ULAB_OK;
}

static int toggle_service_with_retry(event_ctx_t *ctx, const site_t *site,
                                     int enabled, uint32_t retry_seconds,
                                     ulab_error_t *err) {
    bff_site_operation_status_t status;
    struct timespec pause;
    char last_reason[ULAB_MAX_ERR];
    uint64_t now;
    uint64_t deadline;
    uint64_t delay;
    unsigned int attempts;
    int rc;

    if (retry_seconds == 0) {
        return bff_toggle_site_service(ctx->bff, site, enabled, err);
    }
    if (service_retry_time(&now, err)) return ULAB_ERR;
    deadline = now + (uint64_t)retry_seconds * 1000;
    attempts = 0;
    snprintf(last_reason, sizeof(last_reason), "availability not yet checked");

    for (;;) {
        if (ctx->node_monitor != NULL &&
            node_monitor_status(*ctx->node_monitor, err)) return ULAB_ERR;
        if (service_retry_time(&now, err)) return ULAB_ERR;
        if (now >= deadline) break;
        if (bff_get_site_operation_status(ctx->bff, site, &status, err)) {
            return ULAB_ERR;
        }
        if (ctx->node_monitor != NULL &&
            node_monitor_status(*ctx->node_monitor, err)) return ULAB_ERR;

        if (status.busy) {
            snprintf(last_reason, sizeof(last_reason),
                     "site operation busy: %.900s", status.service.reason);
        } else if (!status.service.available) {
            snprintf(err->msg, sizeof(err->msg),
                     "toggleService unavailable site=%.128s: %.700s",
                     site->bff_id, status.service.reason);
            return ULAB_ERR;
        } else {
            if (service_retry_time(&now, err)) return ULAB_ERR;
            if (now >= deadline) {
                snprintf(last_reason, sizeof(last_reason),
                         "availability check exhausted retry window");
                break;
            }
            attempts++;
            rc = bff_toggle_site_service(ctx->bff, site, enabled, err);
            if (rc != ULAB_EBUSY) {
                if (rc == ULAB_OK) ulab_error_clear(err);
                return rc;
            }
            snprintf(last_reason, sizeof(last_reason), "%s", err->msg);
        }

        if (service_retry_time(&now, err)) return ULAB_ERR;
        if (now >= deadline) break;
        delay = deadline - now < 2000 ? deadline - now : 2000;
        ulab_status("SERVICE", "wait operation lock site=%s attempts=%u "
                    "remaining_ms=%llu reason=%.256s", site->bff_id,
                    attempts, (unsigned long long)(deadline - now), last_reason);
        pause.tv_sec = (time_t)(delay / 1000);
        pause.tv_nsec = (long)(delay % 1000) * 1000000;
        if (nanosleep(&pause, NULL) != 0 && errno != EINTR) {
            snprintf(err->msg, sizeof(err->msg),
                     "toggleService retry wait failed: %s", strerror(errno));
            return ULAB_ERR;
        }
    }

    snprintf(err->msg, sizeof(err->msg),
             "toggleService retry window exhausted site=%.128s "
             "seconds=%u attempts=%u last=%.700s", site->bff_id,
             retry_seconds, attempts, last_reason);
    return ULAB_ERR;
}

static int event_toggle_service(event_ctx_t *ctx,
                                const event_spec_t *event,
                                ulab_error_t *err) {
    selector_result_t res;
    size_t i;
    int enabled;
    int rc;

    if (event_state_enabled(event, &enabled, err)) {
        return ULAB_ERR;
    }

    if (selector_resolve_sites(ctx->world, &event->sites, &res, err)) {
        return ULAB_ERR;
    }

    for (i = 0; i < res.count; i++) {
        site_t *site;

        site = &ctx->world->sites[res.idx[i]];
        if (toggle_service_with_retry(ctx, site, enabled,
                                      event->retry_busy_seconds, err)) {
            selector_result_free(&res);
            return ULAB_ERR;
        }
    }

    rc = runtime_set_service(ctx->runtime, enabled, err);
    if (rc == ULAB_OK) {
        rc = runtime_wait_service_state(ctx->runtime, ctx->world,
                                        &res, enabled, err);
    }

    selector_result_free(&res);
    return rc;
}

static int event_toggle_radio(event_ctx_t *ctx,
                              const event_spec_t *event,
                              ulab_error_t *err) {
    selector_result_t res;
    size_t i;
    int enabled;

    if (event_state_enabled(event, &enabled, err)) {
        return ULAB_ERR;
    }

    if (selector_resolve_sites(ctx->world, &event->sites, &res, err)) {
        return ULAB_ERR;
    }

    for (i = 0; i < res.count; i++) {
        site_t *site;

        site = &ctx->world->sites[res.idx[i]];
        if (bff_toggle_site_radio(ctx->bff, site, enabled, err)) {
            selector_result_free(&res);
            return ULAB_ERR;
        }
    }

    selector_result_free(&res);
    return runtime_set_radio(ctx->runtime, enabled, err);
}

int event_runtime(event_ctx_t *ctx,
                  const event_spec_t *event,
                  ulab_error_t *err) {
    selector_result_t res;
    int rc;

    switch (event->type) {
    case EVT_TOGGLE_SERVICE:
        return event_toggle_service(ctx, event, err);

    case EVT_TOGGLE_RADIO:
        return event_toggle_radio(ctx, event, err);

    case EVT_TOGGLE_INTERNET_SWITCH:
        return event_toggle_internet_switch(ctx, event, err);

    case EVT_MARK_NODE_OFFLINE:
        return runtime_mark_node_offline(ctx->runtime, err);

    case EVT_RESTORE_NODE:
        return runtime_restore_nodes(ctx->runtime, err);

    case EVT_CONFIGURE_SITES:
        return event_configure_sites(ctx, event, err);

    case EVT_FAILURE_CONTROL:
        return event_failure_control(ctx, event, err);

    case EVT_SOFTWARE_UPDATE:
        return event_software_update(ctx, event, err);
    case EVT_BOARD_RECOVERY:
        return board_recovery(ctx, event, err);

    case EVT_DISCONNECT_NODES:
        rc = selector_resolve_nodes(ctx->world, &event->nodes, &res, err);
        if (rc == ULAB_OK) {
            rc = runtime_disconnect_nodes(ctx->runtime,
                                          ctx->world,
                                          &res,
                                          err);
        }
        selector_result_free(&res);
        return rc;

    case EVT_RECONNECT_NODES:
        rc = selector_resolve_nodes(ctx->world, &event->nodes, &res, err);
        if (rc == ULAB_OK) {
            rc = runtime_reconnect_nodes(ctx->runtime,
                                         ctx->world,
                                         &res,
                                         err);
        }
        selector_result_free(&res);
        return rc;

    case EVT_RESTART_SITE:
        return event_restart_site(ctx, event, err);

    case EVT_START_UES:
        rc = selector_resolve_ues(ctx->world, &event->ues, &res, err);
        if (rc == ULAB_OK) {
            rc = runtime_ensure_media(ctx->runtime, err);
        }
        if (rc == ULAB_OK) {
            rc = runtime_start_ues_apn(NULL,
                                             ctx->runtime,
                                             ctx->world,
                                             &res,
                                             event->apn,
                                             err);
        }
        selector_result_free(&res);
        return rc;

    case EVT_WAIT_UES_ATTACHED:
        return event_wait_ues_attached(ctx, event, err);

    case EVT_WAIT_UES_DETACHED:
        return event_wait_ues_detached(ctx, event, err);

    case EVT_SET_UE_RATE_POLICY:
    case EVT_WAIT_UE_RATE_LIMITS:
        rc = selector_resolve_ues(ctx->world, &event->ues, &res, err);
        if (rc != ULAB_OK) return rc;
        rc = runtime_ue_rate_policy(ctx->runtime, ctx->world, &res, event, err);
        selector_result_free(&res);
        return rc;

    case EVT_WAIT_UE_SESSIONS:
        return event_wait_ue_sessions(ctx, event, err);

    case EVT_FINALIZE_UE_SESSIONS:
        return event_finalize_ue_sessions(ctx, event, err);

    case EVT_WAIT:
        if (event->amount_mb > 300) {
            snprintf(err->msg, sizeof(err->msg),
                     "wait exceeds 300 seconds");
            return ULAB_ERR;
        }
        ulab_status("WAIT", "%llu sec",
                    (unsigned long long)event->amount_mb);
        sleep((unsigned int)event->amount_mb);
        return ULAB_OK;

    case EVT_RESTART_NODES:
        return event_restart_nodes(ctx, event, err);

    case EVT_WAIT_NODE_CONNECTIVITY:
        return event_wait_node_connectivity(ctx, event, err);

    case EVT_WAIT_NODES_READY:
        rc = selector_resolve_nodes(ctx->world, &event->nodes, &res, err);
        if (rc == ULAB_OK && runtime_is_hardware(ctx->runtime)) {
            uint32_t timeout = 300;
            const char *value = getenv("ULAB_NODE_READY_TIMEOUT_SEC");
            if (event->amount_mb > 900 ||
                (event->amount_mb == 0 && value && ulab_parse_u32(value, &timeout))) {
                snprintf(err->msg, sizeof(err->msg), "invalid hardware node readiness timeout");
                rc = ULAB_ERR;
            } else {
                if (event->amount_mb) timeout = (uint32_t)event->amount_mb;
                rc = hardware_wait_nodes(ctx->bff, ctx->runtime, ctx->world, &res, timeout, err);
            }
        } else if (rc == ULAB_OK) {
            rc = runtime_wait_nodes_ready(ctx->runtime,
                                          ctx->world,
                                          &res,
                                          err);
        }
        selector_result_free(&res);
        return rc;

    default:
        snprintf(err->msg, sizeof(err->msg), "not a runtime event");
        return ULAB_ERR;
    }
}
