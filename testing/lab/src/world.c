/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <jansson.h>
#include <stdlib.h>
#include <string.h>

#include "world.h"
#include "util.h"

static int alloc_world(const scenario_t *s, world_t *w) {

    size_t sites     = s->world.networks * s->world.sites_per_network;
    size_t nodes_per = s->world.tower_per_site +
        s->world.amplifier_per_site +
        s->world.controller_per_site;
    size_t nodes    = sites * nodes_per;
    size_t site_ues = sites * s->world.ues_per_site;
    size_t network_sims = s->world.networks * s->world.sims_per_network;
    size_t ues      = site_ues + network_sims;
    size_t sims_per_subscriber = s->world.sims_per_subscriber ?
        s->world.sims_per_subscriber : 1u;
    size_t subscribers_per_site = (s->world.ues_per_site +
        sims_per_subscriber - 1u) / sims_per_subscriber;
    size_t subscribers_per_network = (s->world.sims_per_network +
        sims_per_subscriber - 1u) / sims_per_subscriber;
    size_t subscribers = sites * subscribers_per_site +
        s->world.networks * subscribers_per_network;
    size_t packages = 0;
    size_t package_idx;

    for (package_idx = 0; package_idx < s->package_count; package_idx++) {
        const package_spec_t *spec = &s->packages[package_idx];

        if (ulab_streq(spec->scope, "organization")) {
            packages++;
        } else if (spec->network_ref[0] != '\0') {
            packages++;
        } else {
            packages += s->world.networks;
        }
    }

    memset(w, 0, sizeof(*w));
    w->networks = s->world.networks ?
        calloc(s->world.networks, sizeof(network_t)) : NULL;
    w->sites = sites ? calloc(sites, sizeof(site_t)) : NULL;
    w->nodes = nodes ? calloc(nodes, sizeof(node_t)) : NULL;
    w->subscribers = subscribers ?
        calloc(subscribers, sizeof(subscriber_t)) : NULL;
    w->ues = ues ? calloc(ues, sizeof(ue_t)) : NULL;
    w->packages = packages ? calloc(packages, sizeof(package_t)) : NULL;
    if ((s->world.networks > 0 && w->networks == NULL) ||
        (sites > 0 && w->sites == NULL) ||
        (nodes > 0 && w->nodes == NULL) ||
        (ues > 0 && (w->subscribers == NULL || w->ues == NULL)) ||
        (packages > 0 && w->packages == NULL)) {
        return ULAB_ERR;
    }

    w->network_count    = s->world.networks;
    w->site_count       = sites;
    w->node_count       = nodes;
    w->subscriber_count = subscribers;
    w->ue_count         = ues;
    w->package_count    = packages;

    return ULAB_OK;
}

static uint32_t seeded_u32(const scenario_t *s,
                           const char *scope,
                           size_t a,
                           size_t b,
                           size_t c) {
    char key[ULAB_MAX_LINE];

    snprintf(key, sizeof(key), "%s:%zu:%zu:%zu", scope, a, b, c);
    return ulab_hash32(key, s->seed);
}


static void ue_ip_for_site_index(size_t site_ue_idx,
                                 char *out,
                                 size_t out_len) {

    size_t host;
    size_t third;
    size_t fourth;

    /*
     * UE CIDR is 192.168.8.0/22. 192.168.8.1 is used by EPC TUN,
     * so the first UE starts at 192.168.8.2. IPs are reused per site
     * because each tower node owns its own isolated UE subnet.
     */
    host = site_ue_idx + 2;
    third = ULAB_UE_SUBNET_BASE_C + (host / 256);
    fourth = host % 256;

    snprintf(out, out_len, "%u.%u.%zu.%zu",
             ULAB_UE_SUBNET_BASE_A,
             ULAB_UE_SUBNET_BASE_B,
             third,
             fourth);
}

static const char *pick_package(const scenario_t *s, size_t ue_idx) {

    uint32_t roll;
    uint32_t acc = 0;
    size_t i;

    roll = seeded_u32(s, "package", ue_idx, 0, 0) % 100u;

    for (i = 0; i < s->package_count; i++) {
        acc += s->packages[i].assign_percent;
        if (roll < acc) {
            return s->packages[i].ref;
        }
    }

    return s->packages[s->package_count - 1].ref;
}

static void make_package_ref(char *out, size_t out_len,
                             const char *base_ref,
                             const char *network_ref) {

    snprintf(out, out_len, "%.96s__%.24s", base_ref, network_ref);
}

static void make_package_name(char *out, size_t out_len,
                              const char *base_name,
                              const network_t *network,
                              const char *run_id) {

    /*
     * Package names are globally unique in the backend.
     * Scope each scenario package template to the generated network id.
     */
    if (network != NULL) {
        snprintf(out, out_len, "%.120s %.120s", base_name, network->id);
    } else {
        snprintf(out, out_len, "%.120s %.120s", base_name, run_id);
    }
}

static void add_package_for_network(world_t *w,
                                    const scenario_t *s,
                                    size_t *idx,
                                    const network_t *network,
                                    size_t package_spec_idx) {

    const package_spec_t *spec = &s->packages[package_spec_idx];
    package_t *p = &w->packages[(*idx)++];

    if (network != NULL) {
        make_package_ref(p->ref, sizeof(p->ref), spec->ref, network->ref);
        ulab_copy(p->network_ref, sizeof(p->network_ref), network->ref);
    } else {
        make_package_ref(p->ref, sizeof(p->ref), spec->ref, "org");
        p->network_ref[0] = '\0';
    }
    ulab_copy(p->base_ref, sizeof(p->base_ref), spec->ref);
    make_package_name(p->name, sizeof(p->name), spec->name, network,
                      w->run_id);
    p->data_mb       = spec->data_mb;
    p->duration_days = spec->duration_days;
    p->duration_minutes = spec->duration_minutes;
    p->amount        = spec->amount;
    ulab_copy(p->currency, sizeof(p->currency), spec->currency);
    ulab_copy(p->country, sizeof(p->country), spec->country);
    p->active = spec->active;
}

static const char *node_display_name(const char *type) {
    if (ulab_streq(type, ULAB_NODE_TOWER)) {
        return "Tower node";
    }
    if (ulab_streq(type, ULAB_NODE_AMPLIFIER)) {
        return "Amplifier node";
    }
    if (ulab_streq(type, ULAB_NODE_CONTROLLER)) {
        return "Controller node";
    }
    return type;
}

static void add_node(world_t *w, size_t *idx, const char *type,
                     const site_t *site, size_t n) {
    node_t *node = &w->nodes[(*idx)++];

    snprintf(node->ref, sizeof(node->ref), "%.32s-%.64s-%03zu", type,
             site->ref, n);
    snprintf(node->id, sizeof(node->id), "%.240s-%.120s", w->run_id,
             node->ref);
    snprintf(node->name, sizeof(node->name), "%s",
             node_display_name(type));
    snprintf(node->type, sizeof(node->type), "%s", type);
    snprintf(node->site_ref, sizeof(node->site_ref), "%s", site->ref);
    snprintf(node->network_ref, sizeof(node->network_ref), "%s",
             site->network_ref);
}

int world_generate(const scenario_t *s,
                   const char *run_id,
                   world_t *w,
                   ulab_error_t *err) {
    size_t i;
    size_t j;
    size_t k;
    size_t site_idx = 0;
    size_t node_idx    = 0;
    size_t package_idx = 0;
    size_t subscriber_idx = 0;
    size_t ue_idx      = 0;
    size_t sims_per_subscriber;

    if (alloc_world(s, w) != ULAB_OK) {
        snprintf(err->msg, sizeof(err->msg), "world allocation failed");
        return ULAB_ERR;
    }
    ulab_copy(w->run_id, sizeof(w->run_id), run_id);
    w->seed = s->seed;
    sims_per_subscriber = s->world.sims_per_subscriber ?
        s->world.sims_per_subscriber : 1u;

    for (i = 0; i < w->network_count; i++) {
        network_t *net = &w->networks[i];
        snprintf(net->ref,  sizeof(net->ref),  "net-%03zu", i + 1);
        snprintf(net->id,   sizeof(net->id),   "%.240s-%.120s", run_id,
                 net->ref);
        snprintf(net->name, sizeof(net->name), "%.255s", net->id);
        if (s->version == ULAB_WEBAPP_SCHEMA_VER)
            snprintf(net->name, sizeof(net->name), "lab-%08x%08x-n%03zu",
                     ulab_hash32(run_id, 0), ulab_hash32(run_id, 4711), i + 1);

        for (j = 0; j < s->package_count; j++) {
            const package_spec_t *spec = &s->packages[j];

            if (ulab_streq(spec->scope, "organization")) {
                if (i == 0) {
                    add_package_for_network(w, s, &package_idx, NULL, j);
                }
                continue;
            }
            if (spec->network_ref[0] != '\0' &&
                !ulab_streq(spec->network_ref, net->ref)) {
                continue;
            }
            add_package_for_network(w, s, &package_idx, net, j);
        }

        for (j = 0; j < s->world.sites_per_network; j++) {
            site_t *site = &w->sites[site_idx++];
            snprintf(site->ref, sizeof(site->ref), "site-%03zu", site_idx);
            snprintf(site->id,  sizeof(site->id), "%.240s-%.120s", run_id,
                     site->ref);
            snprintf(site->name, sizeof(site->name), "%.255s", site->id);
            if (s->version == ULAB_WEBAPP_SCHEMA_VER)
                snprintf(site->name, sizeof(site->name), "lab-%08x%08x-s%03zu",
                         ulab_hash32(run_id, 0), ulab_hash32(run_id, 4711), site_idx);
            snprintf(site->network_ref, sizeof(site->network_ref), "%s",
                     net->ref);
            snprintf(site->location, sizeof(site->location), "Lab");

            for (k = 0; k < s->world.tower_per_site; k++) {
                add_node(w, &node_idx, ULAB_NODE_TOWER, site, k + 1);
            }

            for (k = 0; k < s->world.amplifier_per_site; k++) {
                add_node(w, &node_idx, ULAB_NODE_AMPLIFIER, site, k + 1);
            }

            for (k = 0; k < s->world.controller_per_site; k++) {
                add_node(w, &node_idx, ULAB_NODE_CONTROLLER, site, k + 1);
            }

            for (k = 0; k < s->world.ues_per_site; k++) {
                subscriber_t *sub;
                ue_t *ue = &w->ues[ue_idx];
                size_t num = ue_idx + 1;

                if (k % sims_per_subscriber == 0) {
                    uint32_t phone;
                    size_t sub_num;

                    sub = &w->subscribers[subscriber_idx];
                    sub_num = subscriber_idx + 1;
                    phone = seeded_u32(s, "phone", subscriber_idx, i, j) %
                        10000000u;

                    snprintf(sub->ref, sizeof(sub->ref), "sub-%06zu", sub_num);
                    snprintf(sub->id, sizeof(sub->id), "%.240s-%.120s", run_id,
                             sub->ref);
                    snprintf(sub->name, sizeof(sub->name), "Lab User %zu",
                             sub_num);
                    snprintf(sub->email, sizeof(sub->email),
                             "ulab-%08x-%06zu@ukama.com",
                             ulab_hash32(run_id, s->seed), sub_num);
                    snprintf(sub->phone, sizeof(sub->phone), "+1555%07u",
                             phone);
                    snprintf(sub->network_ref, sizeof(sub->network_ref), "%s",
                             net->ref);
                    snprintf(sub->site_ref, sizeof(sub->site_ref), "%s",
                             site->ref);
                    subscriber_idx++;
                }

                sub = &w->subscribers[subscriber_idx - 1];

                snprintf(ue->ref, sizeof(ue->ref), "ue-%06zu", num);
                snprintf(ue->id, sizeof(ue->id), "%.240s-%.120s",
                         run_id, ue->ref);
                snprintf(ue->iccid, sizeof(ue->iccid),
                         "890100%013zu", num);
                snprintf(ue->imsi, sizeof(ue->imsi), "001010%09zu", num);
                snprintf(ue->subscriber_ref, sizeof(ue->subscriber_ref),
                         "%s", sub->ref);
                snprintf(ue->network_ref, sizeof(ue->network_ref), "%s",
                         net->ref);
                snprintf(ue->site_ref, sizeof(ue->site_ref), "%s",
                         site->ref);
                {
                    const char *picked;
                    const package_spec_t *picked_spec;
                    size_t pidx;

                    picked = pick_package(s, ue_idx);
                    picked_spec = NULL;
                    for (pidx = 0; pidx < s->package_count; pidx++) {
                        if (ulab_streq(s->packages[pidx].ref, picked)) {
                            picked_spec = &s->packages[pidx];
                            break;
                        }
                    }
                    make_package_ref(ue->package_ref,
                                     sizeof(ue->package_ref), picked,
                                     picked_spec != NULL &&
                                     ulab_streq(picked_spec->scope,
                                                "organization") ?
                                     "org" : net->ref);
                }
                ue_ip_for_site_index(k, ue->ip, sizeof(ue->ip));
                ue_idx++;
            }
        }

        /*
         * Backend-only SIM fixtures are deliberately network-scoped. They
         * reuse ue_t so existing `ues:` selectors and SIM/payment helpers do
         * not need a second object model, but they have no site, node, IP, or
         * runtime UE process.
         */
        for (k = 0; k < s->world.sims_per_network; k++) {
            subscriber_t *sub;
            ue_t *ue;
            size_t num;

            if (k % sims_per_subscriber == 0) {
                uint32_t phone;
                size_t sub_num;

                sub = &w->subscribers[subscriber_idx];
                sub_num = subscriber_idx + 1;
                phone = seeded_u32(s, "phone", subscriber_idx, i,
                                   s->world.sites_per_network) % 10000000u;
                snprintf(sub->ref, sizeof(sub->ref), "sub-%06zu", sub_num);
                snprintf(sub->id, sizeof(sub->id), "%.240s-%.120s", run_id,
                         sub->ref);
                snprintf(sub->name, sizeof(sub->name), "Lab User %zu",
                         sub_num);
                snprintf(sub->email, sizeof(sub->email),
                         "ulab-%08x-%06zu@ukama.com",
                         ulab_hash32(run_id, s->seed), sub_num);
                snprintf(sub->phone, sizeof(sub->phone), "+1555%07u",
                         phone);
                snprintf(sub->network_ref, sizeof(sub->network_ref), "%s",
                         net->ref);
                subscriber_idx++;
            }

            sub = &w->subscribers[subscriber_idx - 1];
            ue = &w->ues[ue_idx];
            num = ue_idx + 1;
            snprintf(ue->ref, sizeof(ue->ref), "ue-%06zu", num);
            snprintf(ue->id, sizeof(ue->id), "%.240s-%.120s", run_id,
                     ue->ref);
            snprintf(ue->iccid, sizeof(ue->iccid), "890100%013zu", num);
            snprintf(ue->imsi, sizeof(ue->imsi), "001010%09zu", num);
            snprintf(ue->subscriber_ref, sizeof(ue->subscriber_ref), "%s",
                     sub->ref);
            snprintf(ue->network_ref, sizeof(ue->network_ref), "%s",
                     net->ref);
            {
                const char *picked;
                const package_spec_t *picked_spec;
                size_t pidx;

                picked = pick_package(s, ue_idx);
                picked_spec = NULL;
                for (pidx = 0; pidx < s->package_count; pidx++) {
                    if (ulab_streq(s->packages[pidx].ref, picked)) {
                        picked_spec = &s->packages[pidx];
                        break;
                    }
                }
                make_package_ref(ue->package_ref,
                                 sizeof(ue->package_ref), picked,
                                 picked_spec != NULL &&
                                 ulab_streq(picked_spec->scope,
                                            "organization") ?
                                 "org" : net->ref);
            }
            ue_idx++;
        }
    }
    return ULAB_OK;
}

const char *world_app_version(const node_t *node, const char *app) {

    if (!node || !node->app_versions) {
        return NULL;
    }
    return json_string_value(json_object_get(node->app_versions, app));
}

void world_free(world_t *w) {
    size_t i = 0;

    if (w == NULL) return;
    for (i = 0; w->nodes && i < w->node_count; i++) {
        json_decref(w->nodes[i].app_versions);
    }
    free(w->networks);
    free(w->sites);
    free(w->nodes);
    free(w->subscribers);
    free(w->ues);
    free(w->packages);
    memset(w, 0, sizeof(*w));
}

network_t *world_network_by_ref(world_t *w, const char *ref) {
    size_t i;
    for (i = 0; i < w->network_count; i++) {
        if (ulab_streq(w->networks[i].ref, ref)) return &w->networks[i];
    }
    return NULL;
}

site_t *world_site_by_ref(world_t *w, const char *ref) {
    size_t i;
    for (i = 0; i < w->site_count; i++) {
        if (ulab_streq(w->sites[i].ref, ref)) return &w->sites[i];
    }
    return NULL;
}

node_t *world_node_by_ref(world_t *w, const char *ref) {
    size_t i;
    for (i = 0; i < w->node_count; i++) {
        if (ulab_streq(w->nodes[i].ref, ref)) return &w->nodes[i];
    }
    return NULL;
}

subscriber_t *world_subscriber_by_ref(world_t *w, const char *ref) {
    size_t i;
    for (i = 0; i < w->subscriber_count; i++) {
        if (ulab_streq(w->subscribers[i].ref, ref)) {
            return &w->subscribers[i];
        }
    }
    return NULL;
}

ue_t *world_ue_by_ref(world_t *w, const char *ref) {
    size_t i;
    for (i = 0; i < w->ue_count; i++) {
        if (ulab_streq(w->ues[i].ref, ref)) return &w->ues[i];
    }
    return NULL;
}

package_t *world_package_by_ref(world_t *w, const char *ref) {
    size_t i;
    for (i = 0; i < w->package_count; i++) {
        if (ulab_streq(w->packages[i].ref, ref)) return &w->packages[i];
    }
    return NULL;
}

package_t *world_package_by_base_ref(world_t *w, const char *ref) {
    size_t i;

    for (i = 0; i < w->package_count; i++) {
        if (ulab_streq(w->packages[i].base_ref, ref) ||
            ulab_streq(w->packages[i].ref, ref)) {
            return &w->packages[i];
        }
    }
    return NULL;
}

void world_package_name(world_t *w,
                        const package_t *pkg,
                        const char *base_name,
                        char *out, size_t out_len) {
    make_package_name(out, out_len, base_name,
                      world_network_by_ref(w, pkg->network_ref), w->run_id);
}

package_t *world_package_for_network(world_t *w,
                                     const char *package_ref,
                                     const char *network_ref) {
    size_t i;

    if (package_ref == NULL || network_ref == NULL) {
        return NULL;
    }

    for (i = 0; i < w->package_count; i++) {
        package_t *p = &w->packages[i];

        if (p->network_ref[0] != '\0' &&
            !ulab_streq(p->network_ref, network_ref)) {
            continue;
        }
        if (ulab_streq(p->ref, package_ref) ||
            ulab_streq(p->base_ref, package_ref)) {
            return p;
        }
    }

    return NULL;
}

int world_add_ues(world_t *w, const scenario_t *s, const char *phase,
                  const selector_t *sites, uint32_t count_per_site,
                  const char *package_ref, ulab_error_t *err) {
    (void)w;
    (void)s;
    (void)phase;
    (void)sites;
    (void)count_per_site;
    (void)package_ref;

    snprintf(err->msg, sizeof(err->msg),
             "create_ues is reserved for v1.1 in this build");
    return ULAB_ERR;
}

int world_write_json(const world_t *w, const char *path) {

    FILE *f = fopen(path, "w");
    if (!f) return ULAB_ERR;

    fprintf(f, "{\n");
    fprintf(f, "  \"run_id\": \"%s\",\n",   w->run_id);
    fprintf(f, "  \"seed\": %u,\n",          w->seed);
    fprintf(f, "  \"networks\": %zu,\n",    w->network_count);
    fprintf(f, "  \"sites\": %zu,\n",       w->site_count);
    fprintf(f, "  \"nodes\": %zu,\n",       w->node_count);
    fprintf(f, "  \"subscribers\": %zu,\n", w->subscriber_count);
    fprintf(f, "  \"ues\": %zu,\n",         w->ue_count);
    fprintf(f, "  \"packages\": %zu\n",     w->package_count);
    fprintf(f, "}\n");
    fclose(f);

    return ULAB_OK;
}

void world_print(const world_t *w) {

    if (w == NULL) {
        return;
    }

    printf("World:\n");
    printf("  seed:        %u\n", w->seed);
    printf("  networks:    %zu\n", w->network_count);
    printf("  sites:       %zu\n", w->site_count);
    printf("  nodes:       %zu\n", w->node_count);
    printf("  subscribers: %zu\n", w->subscriber_count);
    printf("  ues:         %zu\n", w->ue_count);
    printf("  packages:    %zu\n", w->package_count);
}
