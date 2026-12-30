/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef ULAB_WORLD_H_
#define ULAB_WORLD_H_

#include "scenario.h"

#define ULAB_NODE_TOWER      "tower"
#define ULAB_NODE_AMPLIFIER  "amplifier"
#define ULAB_NODE_CONTROLLER "controller"

#define ULAB_NODE_KIND_TOWER      "tnode"
#define ULAB_NODE_KIND_AMPLIFIER  "anode"
#define ULAB_NODE_KIND_CONTROLLER "cnode"

#define ULAB_MAX_UES_PER_TOWER 500u
#define ULAB_UE_SUBNET_BASE_A 192u
#define ULAB_UE_SUBNET_BASE_B 168u
#define ULAB_UE_SUBNET_BASE_C 8u
#define ULAB_UE_SUBNET_PREFIX 22u

typedef struct {
    char ref[ULAB_MAX_REF];
    char id[ULAB_MAX_ID];
    char name[ULAB_MAX_NAME];
    char bff_id[ULAB_MAX_ID];
} network_t;

typedef struct {
    char ref[ULAB_MAX_REF];
    char id[ULAB_MAX_ID];
    char name[ULAB_MAX_NAME];
    char network_ref[ULAB_MAX_REF];

    /*
     * Runtime/factory node bundle for this site.
     * A site always has exactly one tower/controller/amplifier triplet.
     * The tower node is the BFF/AddSite access anchor.
     */
    char tnode_id[ULAB_MAX_ID];
    char cnode_id[ULAB_MAX_ID];
    char anode_id[ULAB_MAX_ID];
    char latitude[ULAB_MAX_REF];
    char longitude[ULAB_MAX_REF];
    char location[ULAB_MAX_NAME];
    char created_at[ULAB_MAX_REF];
    char install_date[ULAB_MAX_REF];

    char bff_id[ULAB_MAX_ID];
} site_t;

typedef struct {
    char ref[ULAB_MAX_REF];
    char id[ULAB_MAX_ID];
    char name[ULAB_MAX_NAME];
    char type[ULAB_MAX_REF];
    int physical; /* Inventory node: release run assignment, never delete. */
    struct json_t *app_versions;
    char site_ref[ULAB_MAX_REF];
    char network_ref[ULAB_MAX_REF];
    char bff_id[ULAB_MAX_ID];
} node_t;

typedef struct {
    char ref[ULAB_MAX_REF];
    char id[ULAB_MAX_ID];
    char name[ULAB_MAX_NAME];
    char email[ULAB_MAX_NAME];
    char phone[ULAB_MAX_REF];
    char network_ref[ULAB_MAX_REF];
    char site_ref[ULAB_MAX_REF];
    char bff_id[ULAB_MAX_ID];
} subscriber_t;

typedef struct {
    char ref[ULAB_MAX_REF];
    char id[ULAB_MAX_ID];
    char iccid[ULAB_MAX_ID];
    char imsi[ULAB_MAX_ID];
    char subscriber_ref[ULAB_MAX_REF];
    char network_ref[ULAB_MAX_REF];
    char site_ref[ULAB_MAX_REF];
    char package_ref[ULAB_MAX_REF];
    char ip[ULAB_MAX_REF];
    char bff_id[ULAB_MAX_ID];
    char sim_package_id[ULAB_MAX_ID];
    char pool_sim_id[ULAB_MAX_ID];
    char last_payment_id[ULAB_MAX_ID];
    char last_payment_status[ULAB_MAX_REF];
    uint32_t hardware_slot; /* RF-rack slot; zero for virtual/backend-only SIMs. */
    int  started;
    int  attached;
} ue_t;

typedef struct {
    char     ref[ULAB_MAX_REF];
    char     base_ref[ULAB_MAX_REF];
    char     network_ref[ULAB_MAX_REF];
    char     name[ULAB_MAX_NAME]; /* Immutable creation/ownership name. */
    char     web_name[ULAB_MAX_NAME]; /* UI rename acknowledged in this run. */
    uint64_t data_mb;
    uint32_t duration_days;
    uint32_t duration_minutes;
    double   amount;
    char     currency[ULAB_MAX_REF];
    char     country[ULAB_MAX_REF];
    int      active;
    char     bff_id[ULAB_MAX_ID];
} package_t;

typedef struct {
    char         run_id[ULAB_MAX_ID];
    uint32_t     seed;
    network_t    *networks;
    size_t       network_count;
    site_t       *sites;
    size_t       site_count;
    node_t       *nodes;
    size_t       node_count;
    subscriber_t *subscribers;
    size_t       subscriber_count;
    ue_t         *ues;
    size_t       ue_count;
    package_t    *packages;
    size_t       package_count;
} world_t;

int world_generate(const scenario_t *s,
                   const char *run_id,
                   world_t *w,
                   ulab_error_t *err);
void world_free(world_t *w);
const char *world_app_version(const node_t *node, const char *app);
network_t *world_network_by_ref(world_t *w, const char *ref);
site_t *world_site_by_ref(world_t *w, const char *ref);
node_t *world_node_by_ref(world_t *w, const char *ref);
subscriber_t *world_subscriber_by_ref(world_t *w, const char *ref);
ue_t *world_ue_by_ref(world_t *w, const char *ref);
package_t *world_package_by_ref(world_t *w, const char *ref);
package_t *world_package_by_base_ref(world_t *w, const char *ref);
package_t *world_package_for_network(world_t *w,
                                     const char *package_ref,
                                     const char *network_ref);
void world_package_name(world_t *w,
                        const package_t *pkg,
                        const char *base_name,
                        char *out, size_t out_len);
int world_add_ues(world_t *w,
                  const scenario_t *s,
                  const char *phase,
                  const selector_t *sites,
                  uint32_t count_per_site,
                  const char *package_ref,
                  ulab_error_t *err);
int world_write_json(const world_t *w, const char *path);
void world_print(const world_t *w);

#endif /* ULAB_WORLD_H_ */
