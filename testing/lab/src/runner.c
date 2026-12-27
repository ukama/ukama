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
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <jansson.h>

#include "runner.h"
#include "update_lab.h"
#include "bff.h"
#include "event.h"
#include "runtime.h"
#include "runtime_hardware.h"
#include "log.h"
#include "selector.h"
#include "sim_factory.h"
#include "util.h"
#include "workload.h"
#include "webapp.h"

static void make_run_id(char *out, size_t len, const scenario_t *scenario,
                        const runner_opts_t *opts) {

    time_t now;
    static unsigned int web_sequence;

    if (opts != NULL && opts->run_id[0] != '\0') {
        snprintf(out, len, "%s", opts->run_id);
        return;
    }

    now = time(NULL);
    if (ulab_streq(scenario->provider.type, "hardware")) {
        snprintf(out, len, "hw-%ld-%ld-%u", (long)now, (long)getpid(), ++web_sequence);
        return;
    }
    if (scenario->version == ULAB_WEBAPP_SCHEMA_VER) {
        snprintf(out, len, "web-%ld-%ld-%u", (long)now, (long)getpid(), ++web_sequence);
        return;
    }
    snprintf(out, len, "lab-%s-%u-%ld", scenario->name,
             scenario->seed, (long)now);
}

static int prepare_run(const runner_opts_t *opts,
                       scenario_t *scenario,
                       world_t *world,
                       model_t *model,
                       hardware_config_t *hardware,
                       char *runDir,
                       size_t runDirLen,
                       ulab_error_t *err) {

    char run_id[ULAB_MAX_ID];
    int rc;

    rc = runner_load_scenario(opts, scenario, hardware, err);
    if (rc != ULAB_OK) return rc;

    /* Reject unsupported execution before any run directory or resource. */
    if (scenario_execution_supported(scenario, err)) {
        return ULAB_ESCENARIO;
    }

    make_run_id(run_id, sizeof(run_id), scenario, opts);
    if (ulab_streq(scenario->provider.type, "hardware")) {
        if (world_generate(scenario, run_id, world, err)) return ULAB_EINTERNAL;
        if (hardware_bind_world(hardware, world, err)) return ULAB_ESCENARIO;
    }
    if (!ulab_streq(scenario->provider.type, "hardware") &&
        (opts->repo[0] == '\0' || strstr(opts->repo, "ukama") == NULL)) {
        snprintf(err->msg, sizeof(err->msg), "Missing --repo. Ukama repo root is MUST");
        return ULAB_EUSAGE;
    }
    if (scenario->version == ULAB_WEBAPP_SCHEMA_VER ||
        ulab_streq(scenario->provider.type, "hardware")) {
        if (!webapp_valid_run_id(run_id)) {
            snprintf(err->msg, sizeof(err->msg), "invalid %srun ID: use 1..80 letters/digits/hyphens/underscores, starting with a letter/digit",
                     scenario->version == ULAB_WEBAPP_SCHEMA_VER ? "web-app " : "hardware ");
            return ULAB_ESCENARIO;
        }
        if (webapp_path(runDir, runDirLen, opts->out_dir, run_id, err)) return ULAB_EINTERNAL;
        if (ulab_mkdir_p(opts->out_dir) || mkdir(runDir, 0700)) {
            snprintf(err->msg, sizeof(err->msg), "cannot create new %srun directory; use a unique --run-id",
                     scenario->version == ULAB_WEBAPP_SCHEMA_VER ? "web-app " : "hardware ");
            return ULAB_EINTERNAL;
        }
    } else {
        snprintf(runDir, runDirLen, "%s/%s", opts->out_dir, run_id);
        if (ulab_mkdir_p(runDir)) {
            snprintf(err->msg, sizeof(err->msg), "failed to create run dir");
            return ULAB_EINTERNAL;
        }
    }

    if (!ulab_streq(scenario->provider.type, "hardware") &&
        world_generate(scenario, run_id, world, err)) {
        return ULAB_EINTERNAL;
    }

    if (model_init(model, world)) {
        snprintf(err->msg, sizeof(err->msg), "model init failed");
        return ULAB_EINTERNAL;
    }

    return ULAB_OK;
}

static int scenario_has_software_updates(const scenario_t *scenario) {
    size_t i;
    size_t j;

    if (scenario == NULL) {
        return 0;
    }

    for (i = 0; i < scenario->phase_count; i++) {
        for (j = 0; j < scenario->phases[i].event_count; j++) {
            if (scenario->phases[i].events[j].type ==
                EVT_SOFTWARE_UPDATE) {
                return 1;
            }
        }
    }

    return 0;
}

static int event_uses_ue_runtime(event_type_t type) {
    return type == EVT_TRAFFIC ||
        type == EVT_TRAFFIC_BY_PROFILE ||
        type == EVT_CREATE_UES ||
        type == EVT_START_UES ||
        type == EVT_WAIT_UES_ATTACHED ||
        type == EVT_WAIT_UES_DETACHED ||
        type == EVT_SET_UE_RATE_POLICY ||
        type == EVT_WAIT_UE_RATE_LIMITS ||
        type == EVT_WAIT_UE_SESSIONS ||
        type == EVT_FINALIZE_UE_SESSIONS;
}

static int scenario_uses_ue_runtime(const scenario_t *scenario) {
    size_t i;
    size_t j;

    if (scenario == NULL) {
        return 0;
    }
    if (scenario->runtime.start_ues ||
        scenario->runtime.wait_ues_attached) {
        return 1;
    }
    for (i = 0; i < scenario->phase_count; i++) {
        for (j = 0; j < scenario->phases[i].event_count; j++) {
            if (event_uses_ue_runtime(
                    scenario->phases[i].events[j].type)) {
                return 1;
            }
        }
    }
    return 0;
}

static int scenario_uses_virtual_network(const scenario_t *scenario) {
    return scenario != NULL &&
        (scenario->runtime.start_nodes ||
         scenario->runtime.wait_nodes_ready ||
         scenario_uses_ue_runtime(scenario));
}

static int preflight_software_updates(bff_client_t *bff,
                                      const scenario_t *scenario,
                                      ulab_error_t *err) {
    size_t i;
    size_t j;

    for (i = 0; i < scenario->phase_count; i++) {
        const phase_spec_t *phase;

        phase = &scenario->phases[i];
        for (j = 0; j < phase->event_count; j++) {
            const event_spec_t *event;
            bff_release_t release;
            int found;

            event = &phase->events[j];
            if (event->type != EVT_SOFTWARE_UPDATE) {
                continue;
            }

            memset(&release, 0, sizeof(release));
            found = 0;

            ulab_status("RELEASE",
                        "preflight app=%s version=%s type=app",
                        event->app, event->tag);

            if (bff_get_release(bff, event->app, "app", event->tag,
                                &release, &found, err)) {
                return ULAB_ERR;
            }

            if (!found || !release.available) {
                snprintf(err->msg, sizeof(err->msg),
                         "release unavailable: app=%.128s version=%.128s",
                         event->app, event->tag);
                return ULAB_ERR;
            }

            ulab_status("RELEASE",
                        "available app=%s version=%s desired=%s",
                        release.name, release.version,
                        release.desired ? "true" : "false");
        }
    }

    return ULAB_OK;
}

static void created_path(const char *run_dir, char *path, size_t path_len) {
    snprintf(path, path_len, "%s/created.json", run_dir);
}

static int created_exists(const char *run_dir) {
    char path[ULAB_MAX_PATH];

    created_path(run_dir, path, sizeof(path));
    return access(path, F_OK) == 0;
}

static void write_json_string_array(FILE *f,
                                    const char *name,
                                    const char ids[][ULAB_MAX_ID],
                                    size_t count,
                                    int comma) {
    size_t i;
    int first;

    fprintf(f, "  \"%s\": [", name);
    first = 1;
    for (i = 0; i < count; i++) {
        char esc[ULAB_MAX_ID * 2];

        if (!first) {
            fprintf(f, ", ");
        }
        ulab_json_escape(ids[i], esc, sizeof(esc));
        fprintf(f, "\"%s\"", esc);
        first = 0;
    }
    fprintf(f, "]%s\n", comma ? "," : "");
}

static int created_write(const char *run_dir, const world_t *world) {
    char path[ULAB_MAX_PATH];
    char tmp[ULAB_MAX_PATH];
    char (*ids)[ULAB_MAX_ID];
    const char *suffix = ".tmp";
    size_t suffix_len = 4;
    size_t path_len;
    FILE *f;
    size_t max;
    size_t i;

    if (run_dir == NULL || world == NULL) {
        return ULAB_ERR;
    }

    created_path(run_dir, path, sizeof(path));

    path_len = strlen(path);
    if (path_len + suffix_len + 1 > sizeof(tmp)) {
        fprintf(stderr, "created path too long: %s\n", path);
        return ULAB_ERR;
    }

    memcpy(tmp, path, path_len);
    memcpy(tmp + path_len, suffix, suffix_len + 1);

    max = world->network_count;
    if (world->site_count > max) max = world->site_count;
    if (world->node_count > max) max = world->node_count;
    if (world->subscriber_count > max) max = world->subscriber_count;
    if (world->package_count > max) max = world->package_count;
    if (max == 0) max = 1;

    ids = calloc(max, sizeof(*ids));
    if (ids == NULL) {
        return ULAB_ERR;
    }

    f = fopen(tmp, "w");
    if (f == NULL) {
        free(ids);
        return ULAB_ERR;
    }

    fprintf(f, "{\n");
    fprintf(f, "  \"run_id\": \"%s\",\n", world->run_id);

    memset(ids, 0, max * sizeof(*ids));
    for (i = 0; i < world->network_count; i++) {
        ulab_copy(ids[i], ULAB_MAX_ID, world->networks[i].bff_id);
    }
    write_json_string_array(f, "networks", ids, world->network_count, 1);

    memset(ids, 0, max * sizeof(*ids));
    for (i = 0; i < world->site_count; i++) {
        ulab_copy(ids[i], ULAB_MAX_ID, world->sites[i].bff_id);
    }
    write_json_string_array(f, "sites", ids, world->site_count, 1);

    memset(ids, 0, max * sizeof(*ids));
    for (i = 0; i < world->node_count; i++) {
        ulab_copy(ids[i], ULAB_MAX_ID, world->nodes[i].bff_id);
    }
    write_json_string_array(f, "nodes", ids, world->node_count, 1);

    /* A virtual rerun must never adopt a physical run's cleanup ledger. */
    memset(ids, 0, max * sizeof(*ids));
    for (i = 0; i < world->node_count; i++) {
        if (world->nodes[i].physical) ulab_copy(ids[i], ULAB_MAX_ID, world->nodes[i].bff_id);
    }
    write_json_string_array(f, "physical_nodes", ids, world->node_count, 1);

    memset(ids, 0, max * sizeof(*ids));
    for (i = 0; i < world->subscriber_count; i++) {
        ulab_copy(ids[i], ULAB_MAX_ID, world->subscribers[i].bff_id);
    }
    write_json_string_array(f, "subscribers", ids, world->subscriber_count, 1);

    memset(ids, 0, max * sizeof(*ids));
    for (i = 0; i < world->package_count; i++) {
        ulab_copy(ids[i], ULAB_MAX_ID, world->packages[i].bff_id);
    }
    write_json_string_array(f, "packages", ids, world->package_count, 1);

    fprintf(f, "  \"sims\": [");
    for (i = 0; i < world->ue_count; i++) {
        char id[ULAB_MAX_ID * 2];
        char pool[ULAB_MAX_ID * 2];
        char pkg[ULAB_MAX_ID * 2];

        if (i > 0) fprintf(f, ", ");
        ulab_json_escape(world->ues[i].bff_id, id, sizeof(id));
        ulab_json_escape(world->ues[i].pool_sim_id, pool, sizeof(pool));
        ulab_json_escape(world->ues[i].sim_package_id, pkg, sizeof(pkg));
        fprintf(f, "{\"id\":\"%s\",\"pool_sim_id\":\"%s\","
                   "\"package_id\":\"%s\"}", id, pool, pkg);
    }
    fprintf(f, "]\n");
    fprintf(f, "}\n");

    if (fclose(f) != 0) {
        free(ids);
        unlink(tmp);
        return ULAB_ERR;
    }

    free(ids);

    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return ULAB_ERR;
    }

    return ULAB_OK;
}

static void copy_array_value(json_t *root,
                             const char *name,
                             size_t idx,
                             char *out,
                             size_t out_len) {
    json_t *arr;
    json_t *v;

    arr = json_object_get(root, name);
    if (arr == NULL || !json_is_array(arr) || idx >= json_array_size(arr)) {
        return;
    }

    v = json_array_get(arr, idx);
    if (v != NULL && json_is_string(v) && json_string_value(v) != NULL) {
        ulab_copy(out, out_len, json_string_value(v));
    }
}

static int created_load(const char *run_dir, world_t *world) {
    char path[ULAB_MAX_PATH];
    json_error_t jerr;
    json_t *root;
    json_t *arr;
    size_t i;

    created_path(run_dir, path, sizeof(path));
    root = json_load_file(path, 0, &jerr);
    if (root == NULL || !json_is_object(root)) {
        if (root != NULL) json_decref(root);
        return ULAB_ERR;
    }

    arr = json_object_get(root, "physical_nodes");
    for (i = 0; i < json_array_size(arr); i++) {
        const char *id = json_string_value(json_array_get(arr, i));
        if (id && id[0]) { json_decref(root); return ULAB_ERR; }
    }

    for (i = 0; i < world->network_count; i++) {
        copy_array_value(root, "networks", i, world->networks[i].bff_id,
                         sizeof(world->networks[i].bff_id));
    }
    for (i = 0; i < world->site_count; i++) {
        copy_array_value(root, "sites", i, world->sites[i].bff_id,
                         sizeof(world->sites[i].bff_id));
    }
    for (i = 0; i < world->node_count; i++) {
        copy_array_value(root, "nodes", i, world->nodes[i].bff_id,
                         sizeof(world->nodes[i].bff_id));
    }
    for (i = 0; i < world->subscriber_count; i++) {
        copy_array_value(root, "subscribers", i, world->subscribers[i].bff_id,
                         sizeof(world->subscribers[i].bff_id));
    }
    for (i = 0; i < world->package_count; i++) {
        copy_array_value(root, "packages", i, world->packages[i].bff_id,
                         sizeof(world->packages[i].bff_id));
    }

    arr = json_object_get(root, "sims");
    if (arr != NULL && json_is_array(arr)) {
        for (i = 0; i < json_array_size(arr) && i < world->ue_count; i++) {
            json_t *obj = json_array_get(arr, i);
            json_t *id;
            json_t *pool;
            json_t *pkg;

            if (obj == NULL || !json_is_object(obj)) {
                continue;
            }
            id = json_object_get(obj, "id");
            pool = json_object_get(obj, "pool_sim_id");
            pkg = json_object_get(obj, "package_id");
            if (id != NULL && json_is_string(id)) {
                ulab_copy(world->ues[i].bff_id, sizeof(world->ues[i].bff_id),
                          json_string_value(id));
            }
            if (pool != NULL && json_is_string(pool)) {
                ulab_copy(world->ues[i].pool_sim_id,
                          sizeof(world->ues[i].pool_sim_id),
                          json_string_value(pool));
            }
            if (pkg != NULL && json_is_string(pkg)) {
                ulab_copy(world->ues[i].sim_package_id,
                          sizeof(world->ues[i].sim_package_id),
                          json_string_value(pkg));
            }
        }
    }

    json_decref(root);
    return ULAB_OK;
}

static void created_clear_ids(world_t *world) {
    size_t i;

    for (i = 0; i < world->network_count; i++) world->networks[i].bff_id[0] = '\0';
    for (i = 0; i < world->site_count; i++) world->sites[i].bff_id[0] = '\0';
    for (i = 0; i < world->node_count; i++) world->nodes[i].bff_id[0] = '\0';
    for (i = 0; i < world->subscriber_count; i++) world->subscribers[i].bff_id[0] = '\0';
    for (i = 0; i < world->package_count; i++) world->packages[i].bff_id[0] = '\0';
    for (i = 0; i < world->ue_count; i++) {
        world->ues[i].bff_id[0] = '\0';
        world->ues[i].sim_package_id[0] = '\0';
        world->ues[i].pool_sim_id[0] = '\0';
    }
}

static void created_finalize(const char *run_dir) {
    char path[ULAB_MAX_PATH];
    char final_path[ULAB_MAX_PATH];

    if (run_dir == NULL || run_dir[0] == '\0') {
        return;
    }

    created_path(run_dir, path, sizeof(path));
    snprintf(final_path, sizeof(final_path), "%s/created.final.json", run_dir);
    unlink(final_path);
    rename(path, final_path);
}

static int setup_bff_networks(bff_client_t *bff,
                              const scenario_t *scenario,
                              world_t *world,
                              ulab_error_t *err) {

    size_t i;

    if (!scenario->setup.create_networks) {
        return ULAB_OK;
    }

    for (i = 0; i < world->network_count; i++) {
        ulab_status("NETWORK", "add network %s", world->networks[i].ref);
        if (bff_add_network(bff, &world->networks[i], err)) {
            return ULAB_EBFF;
        }
    }

    return ULAB_OK;
}

static int setup_bff_sites(bff_client_t *bff,
                           const scenario_t *scenario,
                           world_t *world,
                           ulab_error_t *err) {

    network_t *network;
    size_t i;

    if (!scenario->setup.create_sites) {
        return ULAB_OK;
    }

    for (i = 0; i < world->site_count; i++) {
        network = world_network_by_ref(world, world->sites[i].network_ref);
        if (network == NULL) {
            snprintf(err->msg, sizeof(err->msg),
                     "site %s has invalid network ref",
                     world->sites[i].ref);
            return ULAB_EBFF;
        }

        if (bff_wait_site_anchor_online(bff, &world->sites[i], err)) {
            return ULAB_EBFF;
        }

        ulab_status("SITE", "add site %s", world->sites[i].ref);
        if (bff_add_site(bff, &world->sites[i], network, err)) {
            return ULAB_EBFF;
        }
    }

    return ULAB_OK;
}

static int setup_bff_packages(bff_client_t *bff,
                              const scenario_t *scenario,
                              world_t *world,
                              ulab_error_t *err) {

    network_t *network;
    package_t *package;
    size_t i;

    if (!scenario->setup.create_packages) {
        return ULAB_OK;
    }

    for (i = 0; i < world->package_count; i++) {
        package = &world->packages[i];
        network = package->network_ref[0] != '\0' ?
            world_network_by_ref(world, package->network_ref) : NULL;
        if (package->network_ref[0] != '\0' &&
            (network == NULL || network->bff_id[0] == '\0')) {
            snprintf(err->msg, sizeof(err->msg),
                     "package %s has invalid network id",
                     package->ref);
            return ULAB_EBFF;
        }

        ulab_status("PACKAGE", "add package %s", package->ref);
        if (bff_add_package(bff, package, network, err)) {
            return ULAB_EBFF;
        }
        if (!package->active &&
            bff_set_package_active(bff, package, 0, err)) {
            return ULAB_EBFF;
        }
    }

    return ULAB_OK;
}

static int setup_bff_subscribers(bff_client_t *bff,
                                 const scenario_t *scenario,
                                 world_t *world,
                                 ulab_error_t *err) {

    network_t *network;
    subscriber_t *sub;
    size_t i;

    if (!scenario->setup.create_subscribers) {
        return ULAB_OK;
    }

    for (i = 0; i < world->subscriber_count; i++) {
        sub = &world->subscribers[i];
        network = world_network_by_ref(world, sub->network_ref);
        if (network == NULL || network->bff_id[0] == '\0') {
            snprintf(err->msg, sizeof(err->msg),
                     "subscriber %s has invalid network id",
                     sub->ref);
            return ULAB_EBFF;
        }

        ulab_status("SUBSCRIBER", "add subscriber %s", sub->ref);
        if (bff_add_subscriber(bff, sub, network, err)) {
            return ULAB_EBFF;
        }
    }

    return ULAB_OK;
}

static subscriber_t *find_subscriber(world_t *world,
                                     const char *ref) {

    size_t i;

    for (i = 0; i < world->subscriber_count; i++) {
        if (ulab_streq(world->subscribers[i].ref, ref)) {
            return &world->subscribers[i];
        }
    }

    return NULL;
}

static int setup_bff_sim_pool(bff_client_t *bff,
                              world_t *world,
                              const runner_opts_t *opts,
                              const char *run_dir,
                              ulab_error_t *err) {

    char (*pool_iccids)[ULAB_MAX_ID];
    char (*pool_ids)[ULAB_MAX_ID];
    char factory_csv[ULAB_MAX_PATH];
    size_t pool_count;
    size_t max_pool;
    size_t i;
    size_t j;
    world_t fixtures;
    size_t fixture_count;
    int factory_rc;

    if (world->ue_count == 0) {
        return ULAB_OK;
    }

    memset(factory_csv, 0, sizeof(factory_csv));
    fixture_count = 0;
    for (i = 0; i < world->ue_count; i++) {
        if (world->ues[i].hardware_slot == 0) fixture_count++;
    }
    if (fixture_count) {
        fixtures = *world;
        if (fixture_count != world->ue_count) {
            fixtures.ues = calloc(fixture_count, sizeof(*fixtures.ues));
            if (fixtures.ues == NULL) return ULAB_EINTERNAL;
            fixtures.ue_count = fixture_count;
            for (i = j = 0; i < world->ue_count; i++) {
                if (world->ues[i].hardware_slot == 0) fixtures.ues[j++] = world->ues[i];
            }
        }
        factory_rc = sim_factory_prepare_world(opts, &fixtures, run_dir, factory_csv,
                                                sizeof(factory_csv), err);
        if (fixture_count != world->ue_count) {
            if (!factory_rc) {
                for (i = j = 0; i < world->ue_count; i++) {
                    if (world->ues[i].hardware_slot == 0) world->ues[i] = fixtures.ues[j++];
                }
            }
            free(fixtures.ues);
        }
        if (factory_rc) return ULAB_EBFF;
        ulab_status("SIMPOOL", "upload %s type=%s", factory_csv, opts->sim_type);
        if (bff_upload_sims_from_csv(bff, factory_csv, opts->sim_type, err)) return ULAB_EBFF;
    }

    max_pool = world->ue_count * 32;
    if (max_pool < 1024) {
        max_pool = 1024;
    }

    pool_iccids = calloc(max_pool, sizeof(*pool_iccids));
    pool_ids = calloc(max_pool, sizeof(*pool_ids));
    if (pool_iccids == NULL || pool_ids == NULL) {
        snprintf(err->msg, sizeof(err->msg),
                 "out of memory reading SIM pool");
        free(pool_iccids);
        free(pool_ids);
        return ULAB_EINTERNAL;
    }

    ulab_status("SIMPOOL", "get unassigned sims type=%s", opts->sim_type);
    if (bff_get_sims_from_pool(bff, opts->sim_type, pool_iccids, pool_ids,
                               max_pool, &pool_count, err)) {
        free(pool_iccids);
        free(pool_ids);
        return ULAB_EBFF;
    }

    for (i = 0; i < world->ue_count; i++) {
        int found;

        found = 0;
        for (j = 0; j < pool_count; j++) {
            if (!ulab_streq(world->ues[i].iccid, pool_iccids[j])) {
                continue;
            }

            ulab_copy(world->ues[i].pool_sim_id,
                      sizeof(world->ues[i].pool_sim_id), pool_ids[j]);
            found = 1;
            break;
        }

        if (!found) {
            snprintf(err->msg, sizeof(err->msg),
                     "SIM iccid=%s for ue=%s is not "
                     "available as UNASSIGNED in SIM pool",
                     world->ues[i].iccid, world->ues[i].ref);
            free(pool_iccids);
            free(pool_ids);
            return ULAB_EBFF;
        }

        ulab_status("SIMPOOL", "match ue %s iccid=%s imsi=%s pool=%s",
                    world->ues[i].ref, world->ues[i].iccid,
                    world->ues[i].imsi, world->ues[i].pool_sim_id);
    }

    free(pool_iccids);
    free(pool_ids);

    return ULAB_OK;
}

static int setup_bff_sims(bff_client_t *bff,
                          const scenario_t *scenario,
                          world_t *world,
                          const runner_opts_t *opts,
                          ulab_error_t *err) {

    subscriber_t *sub;
    network_t *network;
    package_t *package;
    ue_t *ue;
    int active;
    size_t i;

    if (!scenario->setup.create_sims) {
        return ULAB_OK;
    }

    for (i = 0; i < world->ue_count; i++) {
        ue = &world->ues[i];

        sub = find_subscriber(world, ue->subscriber_ref);
        network = world_network_by_ref(world, ue->network_ref);
        package = world_package_for_network(world, ue->package_ref,
                                            ue->network_ref);

        if (sub == NULL || !ulab_streq(sub->ref, ue->subscriber_ref)) {
            snprintf(err->msg, sizeof(err->msg),
                     "ue %s has invalid subscriber ref", ue->ref);
            return ULAB_EBFF;
        }

        if (network == NULL || network->bff_id[0] == '\0') {
            snprintf(err->msg, sizeof(err->msg),
                     "ue %s has invalid network id", ue->ref);
            return ULAB_EBFF;
        }

        if (package == NULL || package->bff_id[0] == '\0') {
            snprintf(err->msg, sizeof(err->msg),
                     "ue %s has invalid package id", ue->ref);
            return ULAB_EBFF;
        }

        /*
         * allocateSim is authoritative for this setup path.
         * We pass package_id into allocateSim, so it assigns the SIM to the
         * subscriber/network and binds the package. Do not clear, re-add, or
         * explicitly activate the SIM here; doing so creates duplicate package
         * rows and can fail when the SIM is already active.
         */
        ulab_status("SIM", "allocate sim %s iccid=%s", ue->ref,
                    ue->iccid);
        if (bff_allocate_sim_from_pool(bff, ue, sub, network, package,
                                       opts->sim_type, err)) {
            return ULAB_EBFF;
        }

        active = 0;
        ulab_status("SIM", "verify sim package %s package=%s",
                    ue->ref, package->ref);
        if (bff_get_packages_for_sim(bff, ue, package->bff_id, &active,
                                     err)) {
            return ULAB_EBFF;
        }

        if (!active) {
            snprintf(err->msg, sizeof(err->msg),
                     "ue %s sim allocated but package %s is not active",
                     ue->ref, package->bff_id);
            return ULAB_EBFF;
        }

        ulab_copy(ue->sim_package_id,
                  sizeof(ue->sim_package_id),
                  package->bff_id);

        if (sim_factory_wait_asr(opts, ue, err)) {
            return ULAB_EBFF;
        }
    }

    return ULAB_OK;
}

static int setup_bff_world(bff_client_t *bff,
                           const scenario_t *scenario,
                           world_t *world,
                           const runner_opts_t *opts,
                           const char *run_dir,
                           ulab_error_t *err) {

    if (setup_bff_networks(bff, scenario, world, err)) {
        return ULAB_EBFF;
    }
    created_write(run_dir, world);

    if (setup_bff_sites(bff, scenario, world, err)) {
        return ULAB_EBFF;
    }
    created_write(run_dir, world);

    if (setup_bff_sim_pool(bff, world, opts, run_dir, err)) {
        return ULAB_EBFF;
    }
    created_write(run_dir, world);

    if (setup_bff_packages(bff, scenario, world, err)) {
        return ULAB_EBFF;
    }
    created_write(run_dir, world);

    if (setup_bff_subscribers(bff, scenario, world, err)) {
        return ULAB_EBFF;
    }
    created_write(run_dir, world);

    if (setup_bff_sims(bff, scenario, world, opts, err)) {
        return ULAB_EBFF;
    }
    created_write(run_dir, world);

    return ULAB_OK;
}

static int start_runtime_sites(const char *repo,
                               const scenario_t *scenario,
                               world_t *world,
                               runtime_t *runtime,
                               ulab_error_t *err) {

    if (runtime_is_hardware(runtime)) {
        return world->site_count ? hardware_runtime_power(runtime, 1, err) : ULAB_OK;
    }
    if (!scenario->runtime.start_nodes) {
        return ULAB_OK;
    }

    return runtime_build_and_start_sites(repo, runtime, world, err) ?
        ULAB_ERUNTIME : ULAB_OK;
}

static int wait_runtime_nodes(const scenario_t *scenario,
                              world_t *world,
                              runtime_t *runtime,
                              ulab_error_t *err) {

    selector_t all;
    selector_result_t nodes;
    int rc;

    if (runtime_is_hardware(runtime)) return ULAB_OK;
    if (!scenario->runtime.wait_nodes_ready) {
        return ULAB_OK;
    }

    memset(&all, 0, sizeof(all));
    memset(&nodes, 0, sizeof(nodes));
    all.kind = SEL_ALL;

    rc = selector_resolve_nodes(world, &all, &nodes, err);
    if (rc != ULAB_OK) {
        return ULAB_ERUNTIME;
    }

    ulab_status("NODE", "wait nodes ready");
    rc = runtime_wait_nodes_ready(runtime, world, &nodes, err);
    selector_result_free(&nodes);

    return rc == ULAB_OK ? ULAB_OK : ULAB_ERUNTIME;
}

static int runtime_all_ues(const scenario_t *scenario,
                           world_t *world,
                           runtime_t *runtime,
                           ulab_error_t *err) {

    selector_t all;
    selector_result_t ues;
    int rc;

    memset(&all, 0, sizeof(all));
    memset(&ues, 0, sizeof(ues));
    all.kind = SEL_ALL;

    if (!scenario->runtime.start_ues &&
        !scenario->runtime.wait_ues_attached) {
        return ULAB_OK;
    }

    rc = selector_resolve_ues(world, &all, &ues, err);
    if (rc != ULAB_OK) {
        return ULAB_ERUNTIME;
    }

    if (scenario->runtime.start_ues) {
        ulab_status("MEDIA", "start media");
        rc = runtime_ensure_media(runtime, err);
        if (rc != ULAB_OK) {
            selector_result_free(&ues);
            return ULAB_ERUNTIME;
        }

        ulab_status("UE", "start ues");
        rc = runtime_build_and_start_ues(NULL, runtime, world, &ues, err);
        if (rc != ULAB_OK) {
            selector_result_free(&ues);
            return ULAB_ERUNTIME;
        }
    }

    if (scenario->runtime.wait_ues_attached) {
        ulab_status("UE", "wait ues attached");
        rc = runtime_wait_ues_attached(runtime, world, &ues, err);
        if (rc != ULAB_OK) {
            selector_result_free(&ues);
            return ULAB_ERUNTIME;
        }
    }

    selector_result_free(&ues);

    return ULAB_OK;
}

typedef enum {
    CHECK_RUN_ALL = 0,
    CHECK_RUN_LIVE_RUNTIME,
    CHECK_RUN_FINAL
} check_run_mode_t;

static int is_live_runtime_check(const check_spec_t *check) {
    return check != NULL &&
        (check->immediate ||
         check->type == CHECK_UE_PDN ||
         check->type == CHECK_UE_ATTACHED ||
         check->type == CHECK_TRAFFIC_ALLOWED ||
         check->type == CHECK_TRAFFIC_BLOCKED ||
         check->type == CHECK_TRAFFIC_UNAVAILABLE ||
         check->type == CHECK_NODE_VERSION_EQUALS ||
         check->type == CHECK_UE_ADDRESSING ||
         check->type == CHECK_UE_APN ||
         check->type == CHECK_NODE_HEALTH_OK);
}

static int check_mode_includes(const check_ctx_t *ctx, const check_spec_t *check,
                               check_run_mode_t mode) {
    int live_runtime;

    if (mode == CHECK_RUN_ALL) {
        return 1;
    }

    live_runtime = is_live_runtime_check(check);
    if (runtime_is_hardware(ctx->runtime) &&
        (check->type == CHECK_UE_ATTACHED || check->type == CHECK_NODE_READY)) {
        live_runtime = 1;
    }
    if (mode == CHECK_RUN_LIVE_RUNTIME) {
        return live_runtime;
    }

    return !live_runtime;
}

static int run_checks_mode(check_ctx_t *ctx,
                           const check_spec_t *checks,
                           size_t count,
                           report_t *report,
                           check_run_mode_t mode,
                           ulab_error_t *err) {

    check_result_t result;
    size_t i;
    int failed;

    failed = 0;

    for (i = 0; i < count; i++) {
        if (!check_mode_includes(ctx, &checks[i], mode)) {
            continue;
        }

        memset(&result, 0, sizeof(result));
        err->msg[0] = '\0';
        if (check_run(ctx, &checks[i], &result, err)) {
            result.passed = 0;
            result.skipped = 0;
            if (result.name[0] == '\0') {
                ulab_copy(result.name, sizeof(result.name),
                          scenario_check_name(checks[i].type));
            }
            snprintf(result.detail, sizeof(result.detail),
                     "execution error: %.900s",
                     err->msg[0] ? err->msg : "unknown checker error");
            report_check(report, &result);
            return ULAB_ERR;
        }

        report_check(report, &result);
        if (!result.passed && !result.skipped) {
            failed = 1;
        }
    }

    return failed ? ULAB_ERR : ULAB_OK;
}

static int run_deferred_checks(check_ctx_t *ctx,
                               const scenario_t *scenario,
                               report_t *report,
                               check_run_mode_t mode,
                               ulab_error_t *err) {
    size_t i;
    int rc;

    if (scenario == NULL) {
        return ULAB_OK;
    }

    for (i = 0; i < scenario->phase_count; i++) {
        rc = run_checks_mode(ctx,
                             scenario->phases[i].checks,
                             scenario->phases[i].check_count,
                             report, mode, err);
        if (rc != ULAB_OK) {
            return rc;
        }
    }

    return run_checks_mode(ctx, scenario->final_checks,
                           scenario->final_check_count,
                           report, mode, err);
}


static int cleanup_disabled_by_env(void) {
    const char *v;

    v = getenv("ULAB_NO_CLEANUP");
    return v != NULL && v[0] != '\0' && !ulab_streq(v, "0");
}

static unsigned int cdr_wait_seconds(void) {
    const char *v;
    char *end;
    unsigned long sec;

    v = getenv("ULAB_CDR_WAIT_SEC");
    if (v == NULL || v[0] == '\0') {
        return 60u;
    }

    end = NULL;
    sec = strtoul(v, &end, 10);
    if (end == v || sec > 300ul) {
        return 60u;
    }

    return (unsigned int)sec;
}

static void init_check_ctx(check_ctx_t *ctx,
                           const scenario_t *scenario,
                           world_t *world,
                           model_t *model,
                           bff_client_t *bff,
                           runtime_t *runtime,
                           const char *sim_type) {

    memset(ctx, 0, sizeof(*ctx));
    ctx->scenario = scenario;
    ctx->world    = world;
    ctx->model    = model;
    ctx->bff      = bff;
    ctx->runtime  = runtime;
    ctx->sim_type = sim_type;
}

static void init_event_ctx(event_ctx_t *ctx,
                           scenario_t *scenario,
                           world_t *world,
                           model_t *model,
                           bff_client_t *bff,
                           runtime_t *runtime,
                           const char *phaseName,
                           const char *sim_type) {

    memset(ctx, 0, sizeof(*ctx));
    ctx->scenario   = scenario;
    ctx->world      = world;
    ctx->model      = model;
    ctx->bff        = bff;
    ctx->runtime    = runtime;
    ctx->phaseName  = phaseName;
    ctx->sim_type   = sim_type;
}

static int check_node_monitor(node_monitor_t *monitor, report_t *report,
                               ulab_error_t *err) {
    check_result_t result;

    if (node_monitor_status(monitor, err) == ULAB_OK) {
        return ULAB_OK;
    }
    memset(&result, 0, sizeof(result));
    ulab_copy(result.name, sizeof(result.name), "node_connectivity_monitor");
    ulab_copy(result.detail, sizeof(result.detail), err->msg);
    report_check(report, &result);
    return ULAB_ERR;
}

static int run_phase(scenario_t *scenario,
                     world_t *world,
                     model_t *model,
                     bff_client_t *bff,
                     runtime_t *runtime,
                     report_t *report,
                     phase_spec_t *phase,
                     node_monitor_t **monitor,
                     const char *sim_type,
                     ulab_error_t *err) {

    event_ctx_t event_ctx;
    check_ctx_t check_ctx;
    size_t i;
    int rc;

    ulab_status("PHASE", "%s", phase->name);
    init_event_ctx(&event_ctx, scenario, world, model, bff,
                   runtime, phase->name, sim_type);
    event_ctx.node_monitor = monitor;

    for (i = 0; i < phase->event_count; i++) {
        if (check_node_monitor(*monitor, report, err)) {
            return ULAB_ERR;
        }
        rc = event_run(&event_ctx, &phase->events[i], err);
        report_event(report, phase->name, &phase->events[i],
                     rc == ULAB_OK, rc == ULAB_OK ? "ok" : err->msg);
        if (rc != ULAB_OK) {
            return rc;
        }
    }

    init_check_ctx(&check_ctx, scenario, world, model, bff, runtime,
                   sim_type);
    if (check_node_monitor(*monitor, report, err)) {
        return ULAB_ERR;
    }
    rc = run_checks_mode(&check_ctx, phase->checks,
                         phase->check_count, report,
                         CHECK_RUN_LIVE_RUNTIME, err);
    return rc != ULAB_OK ? rc : check_node_monitor(*monitor, report, err);
}

static void write_world_artifact(const world_t *world,
                                 const char *runDir) {

    char path[ULAB_MAX_PATH * 2];

    snprintf(path, sizeof(path), "%s/world.json", runDir);
    world_write_json(world, path);
}

static void write_model_artifact(const model_t *model,
                                 const char *runDir) {

    char path[ULAB_MAX_PATH * 2];

    snprintf(path, sizeof(path), "%s/model.json", runDir);
    model_write_json(model, path);
}

static void collect_failure_logs_once(runtime_t *runtime,
                                      world_t *world,
                                      int *attempted) {
    ulab_error_t diag_err;

    if (runtime == NULL || world == NULL || attempted == NULL ||
        *attempted || runtime->run_dir[0] == '\0') {
        return;
    }

    *attempted = 1;
    memset(&diag_err, 0, sizeof(diag_err));
    ulab_status("DIAG",
                "failure detected; collect structured node error logs");

    if (runtime_collect_failure_logs(runtime, world, &diag_err)) {
        ulab_log_error("failure log collection failed: %s",
                       diag_err.msg);
        if (runtime->logf != NULL) {
            fprintf(runtime->logf,
                    "failure log collection failed: %s\n",
                    diag_err.msg);
            fflush(runtime->logf);
        }
    }
}

static int cleanup_run(bff_client_t *bff,
                       runtime_t *runtime,
                       world_t *world,
                       const char *run_dir,
                       int *failure_logs_attempted,
                       int cleanup_runtime) {

    ulab_error_t cleanup_err;
    int failures;

    failures = 0;

    if (cleanup_runtime) {
        memset(&cleanup_err, 0, sizeof(cleanup_err));
        ulab_status("CLEANUP", "detach UE sessions");
        if (runtime_detach_ues(runtime, world, &cleanup_err)) {
            failures++;
            if (report_cleanup_errors_suppressed()) {
                ulab_log_warn("%s", cleanup_err.msg);
            } else {
                ulab_log_error("%s", cleanup_err.msg);
            }
            if (!report_cleanup_errors_suppressed()) {
                collect_failure_logs_once(runtime, world,
                                          failure_logs_attempted);
            }
        }

        memset(&cleanup_err, 0, sizeof(cleanup_err));
        ulab_status("CLEANUP", "cleanup UE runtime");
        if (runtime_cleanup_ues(runtime, world, &cleanup_err)) {
            failures++;
            if (report_cleanup_errors_suppressed()) {
                ulab_log_warn("%s", cleanup_err.msg);
            } else {
                ulab_log_error("%s", cleanup_err.msg);
            }
            if (!report_cleanup_errors_suppressed()) {
                collect_failure_logs_once(runtime, world,
                                          failure_logs_attempted);
            }
        }
    }

    memset(&cleanup_err, 0, sizeof(cleanup_err));
    ulab_status("CLEANUP", "delete backend resources");
    if (bff_cleanup_world(bff, world, &cleanup_err)) {
        failures++;
        if (report_cleanup_errors_suppressed()) {
            ulab_log_warn("%s", cleanup_err.msg);
        } else {
            ulab_log_error("%s", cleanup_err.msg);
        }
        if (!report_cleanup_errors_suppressed()) {
            collect_failure_logs_once(runtime, world,
                                      failure_logs_attempted);
        }
    }

    if (cleanup_runtime) {
        memset(&cleanup_err, 0, sizeof(cleanup_err));
        ulab_status("CLEANUP", "%s", runtime_is_hardware(runtime) ?
                    "stop rack media and DUT power" : "stop media/nodes/network");
        if (runtime_cleanup_infra(runtime, world, &cleanup_err)) {
            failures++;
            if (report_cleanup_errors_suppressed()) {
                ulab_log_warn("%s", cleanup_err.msg);
            } else {
                ulab_log_error("%s", cleanup_err.msg);
            }
            if (!report_cleanup_errors_suppressed()) {
                collect_failure_logs_once(runtime, world,
                                          failure_logs_attempted);
            }
        }
    }

    if (failures == 0) {
        created_finalize(run_dir);
    }

    return failures == 0 ? ULAB_OK : ULAB_ERR;
}

static int preclean_existing_run(bff_client_t *bff,
                                 runtime_t *runtime,
                                 world_t *world,
                                 const char *run_dir,
                                 int *failure_logs_attempted,
                                 ulab_error_t *err) {
    int rc;

    if (!created_exists(run_dir)) {
        return ULAB_OK;
    }

    ulab_status("CLEANUP", "existing created.json found; cleaning run first");

    if (created_load(run_dir, world)) {
        snprintf(err->msg, sizeof(err->msg),
                 "failed to load existing created.json for cleanup");
        return ULAB_ERR;
    }

    rc = cleanup_run(bff, runtime, world, run_dir,
                     failure_logs_attempted, 1);
    created_clear_ids(world);

    if (rc != ULAB_OK) {
        snprintf(err->msg, sizeof(err->msg),
                 "pre-cleanup failed for existing run_id");
        return ULAB_ERR;
    }

    return ULAB_OK;
}

static int runner_validate_one(const runner_opts_t *opts) {

    scenario_t *scenario;
    world_t world;
    model_t model;
    bff_client_t bff;
    runtime_t runtime;
    report_t report;
    ulab_error_t err;
    ulab_error_t restore_err = {{0}};
    char runDir[ULAB_MAX_PATH];
    check_ctx_t check_ctx;
    size_t i;
    int rc;
    int cleanup_rc;
    int skip_cleanup;
    int no_cleanup;
    int failure_logs_attempted;
    int bff_opened;
    int preparation_failed;
    int backend_started = 0;
    int hardware_session_failed = 0;
    hardware_config_t hardware;
    node_monitor_t *monitor = NULL;

    if (workload_is_file(opts->scenario_path)) {
        if (opts->provider[0] != '\0' || opts->hardware_config[0] != '\0') {
            fprintf(stderr, "provider overrides and hardware config are not supported for workloads\n");
            return ULAB_EUSAGE;
        }
        if (opts->repo[0] == '\0' || strstr(opts->repo, "ukama") == NULL) {
            fprintf(stderr, "Missing --repo. Ukama repo root is MUST\n");
            return ULAB_EUSAGE;
        }
        return workload_run(opts, 0);
    }

    scenario = NULL;
    rc = ULAB_OK;
    cleanup_rc = ULAB_OK;
    skip_cleanup = 0;
    no_cleanup = cleanup_disabled_by_env();
    failure_logs_attempted = 0;
    bff_opened = 0;
    preparation_failed = 0;
    memset(&world,   0, sizeof(world));
    memset(&model,   0, sizeof(model));
    memset(&bff,     0, sizeof(bff));
    memset(&runtime, 0, sizeof(runtime));
    memset(&report,  0, sizeof(report));
    memset(&err,     0, sizeof(err));
    memset(runDir,   0, sizeof(runDir));

    scenario = calloc(1, sizeof(*scenario));
    if (scenario == NULL) {
        return ULAB_EINTERNAL;
    }

    rc = prepare_run(opts, scenario, &world, &model, &hardware, runDir,
                     sizeof(runDir), &err);
    if (rc != ULAB_OK) {
        skip_cleanup = 1;
        preparation_failed = 1;
        goto done;
    }

    ulab_status("SCENARIO", "%s", scenario->name);
    if (scenario->description[0] != '\0') {
        ulab_status("PURPOSE", "%s", scenario->description);
    }

    if (report_open(&report, scenario, world.run_id, runDir)) {
        snprintf(err.msg, sizeof(err.msg), "failed to open report files");
        rc = ULAB_EINTERNAL;
        if (scenario->version == ULAB_WEBAPP_SCHEMA_VER) skip_cleanup = 1;
        goto done;
    }
    report_world(&world);
    write_world_artifact(&world, runDir);

    if (ulab_streq(scenario->status, "skip") ||
        ulab_streq(scenario->status, "wip")) {
        ulab_status("SKIP", "%s status=%s", scenario->name,
                    scenario->status);
        skip_cleanup = 1;
        if (scenario->version == ULAB_WEBAPP_SCHEMA_VER) report.scenario_skipped = 1;
        rc = ULAB_OK;
        goto done;
    }

    if (scenario->version == ULAB_WEBAPP_SCHEMA_VER) {
        skip_cleanup = 1; /* webapp_execute owns its bounded cleanup. */
        rc = webapp_run_local(opts, scenario, &world, &report, runDir, &err);
        goto done;
    }

    if (update_preflight(scenario, &world, opts->script_dir, 1, &err)) {
        preparation_failed = 1;
        skip_cleanup = 1;
        rc = ULAB_ERUNTIME;
        goto done;
    }
    rc = runtime_init(&runtime, scenario->provider.type,
                      opts->script_dir, runDir, opts->repo);
    if (rc != ULAB_OK) { rc = ULAB_ERUNTIME; goto done; }
    if (scenario->runtime.apn[0]) {
        ulab_copy(runtime.apn, sizeof(runtime.apn), scenario->runtime.apn);
    }
    if (runtime_is_hardware(&runtime) &&
        hardware_runtime_open(&runtime, &hardware, &world, &err)) {
        preparation_failed = 1;
        rc = ULAB_ERUNTIME;
        goto done;
    }

    rc = bff_init(&bff, opts->bff_url, runDir);
    bff_opened = 1;
    if (rc != ULAB_OK) {
        rc = ULAB_EBFF;
        goto done;
    }

    if (scenario_has_software_updates(scenario)) {
        rc = preflight_software_updates(&bff, scenario, &err);
        if (rc != ULAB_OK) {
            skip_cleanup = 1;
            rc = ULAB_EBFF;
            goto done;
        }
    }

    rc = runtime_is_hardware(&runtime) ? ULAB_OK :
        preclean_existing_run(&bff, &runtime, &world, runDir,
                              &failure_logs_attempted, &err);
    if (rc != ULAB_OK) {
        rc = ULAB_EBFF;
        goto done;
    }

    if (!runtime_is_hardware(&runtime) && scenario_uses_virtual_network(scenario)) {
        rc = runtime_ensure_network(&runtime, &err);
        if (rc != ULAB_OK) {
            rc = ULAB_ERUNTIME;
            goto done;
        }
        ulab_status("SITE", "factory/build/start site node bundles");
    }
    rc = start_runtime_sites(opts->repo, scenario, &world, &runtime, &err);
    if (rc != ULAB_OK) {
        goto done;
    }

    rc = wait_runtime_nodes(scenario, &world, &runtime, &err);
    if (rc != ULAB_OK) {
        goto done;
    }

    if (update_versions(scenario, &world, &runtime, &err)) {
        rc = ULAB_ERUNTIME;
        goto done;
    }

    ulab_status("BACKEND", "creating backend world resources");
    backend_started = 1;
    rc = setup_bff_world(&bff, scenario, &world, opts, runDir, &err);
    if (rc != ULAB_OK) {
        goto done;
    }

    model_sync_world(&model, &world);
    write_world_artifact(&world, runDir);

    rc = runtime_all_ues(scenario, &world, &runtime, &err);
    if (rc != ULAB_OK) {
        goto done;
    }

    for (i = 0; i < scenario->phase_count; i++) {
        rc = run_phase(scenario, &world, &model, &bff, &runtime,
                       &report, &scenario->phases[i], &monitor,
                       opts->sim_type, &err);
        if (rc != ULAB_OK) {
            goto done;
        }
    }

    init_check_ctx(&check_ctx, scenario, &world, &model, &bff, &runtime,
                   opts->sim_type);

    rc = run_checks_mode(&check_ctx, scenario->final_checks,
                         scenario->final_check_count, &report,
                         CHECK_RUN_LIVE_RUNTIME, &err);
    if (rc != ULAB_OK) {
        goto done;
    }

    if (scenario_uses_ue_runtime(scenario)) {
        unsigned int wait_sec;

        ulab_status("UE", "detach sessions before validation checks");
        rc = runtime_detach_ues(&runtime, &world, &err);
        if (rc != ULAB_OK) {
            rc = ULAB_ERUNTIME;
            goto done;
        }

        wait_sec = cdr_wait_seconds();
        if (wait_sec > 0) {
            ulab_status("CDR", "wait %u sec for PCRF CDR publisher",
                        wait_sec);
            sleep(wait_sec);
        }

        rc = runtime_collect_cdr_diagnostics(&runtime, &world, &err);
        if (rc != ULAB_OK) {
            rc = ULAB_ERUNTIME;
            goto done;
        }
    }

    ulab_status("VERIFY", "run checks");
    rc = run_deferred_checks(&check_ctx, scenario, &report,
                             CHECK_RUN_FINAL, &err);

    write_model_artifact(&model, runDir);

    if (rc == ULAB_OK && (report.failed || report.event_failed)) {
        rc = ULAB_ERR;
    }

done:
    if (runtime_is_hardware(&runtime)) {
        ulab_error_t health_err = {{0}};
        hardware_session_failed = hardware_runtime_healthy(&runtime, &health_err);
        if (hardware_session_failed && rc == ULAB_OK) {
            err = health_err;
            rc = ULAB_ERUNTIME;
        }
    }
    /* Join before deleting resources or closing the main BFF client. */
    if (monitor != NULL) {
        ulab_error_t monitor_err;

        memset(&monitor_err, 0, sizeof(monitor_err));
        if (node_monitor_stop(&monitor, &monitor_err) && rc == ULAB_OK) {
            err = monitor_err;
            rc = ULAB_ERR;
        }
    }
    if (err.msg[0] != '\0') {
        ulab_log_error("%s", err.msg);
    }

    if (runtime.failure_controls) {
        if (runtime_restore_failure_controls(&runtime, &restore_err)) {
            ulab_log_error("%s", restore_err.msg);
            rc = ULAB_ERUNTIME;
            preparation_failed = 1;
        }
    }
    if (rc != ULAB_OK && !skip_cleanup) {
        collect_failure_logs_once(&runtime, &world,
                                  &failure_logs_attempted);
    }

    if (!skip_cleanup && no_cleanup) {
        ulab_status("CLEANUP", "skip cleanup (ULAB_NO_CLEANUP=%s)",
                    getenv("ULAB_NO_CLEANUP"));
    } else if (runtime_is_hardware(&runtime) && (!backend_started || skip_cleanup)) {
        ulab_error_t hardware_err = {{0}};
        cleanup_rc = hardware_runtime_cleanup(&runtime, &hardware_err);
        if (cleanup_rc) ulab_log_warn("%s", hardware_err.msg);
        report_set_cleanup(&report, cleanup_rc != ULAB_OK);
        if (cleanup_rc && rc == ULAB_OK) rc = ULAB_ERUNTIME;
    } else if (!skip_cleanup) {
        cleanup_rc = cleanup_run(
            &bff, &runtime, &world, runDir, &failure_logs_attempted,
            runtime_is_hardware(&runtime) || scenario_uses_virtual_network(scenario));
        report_set_cleanup(&report, cleanup_rc != ULAB_OK);
        if (cleanup_rc != ULAB_OK && rc == ULAB_OK &&
            !report_cleanup_errors_suppressed()) {
            rc = ULAB_ERR;
        }
    }

    if (runtime.failure_controls) {
        report_set_cleanup(&report, 1);
    }

    /* Rack cleanup failures, including lease loss during teardown, cannot turn
     * an xfail scenario into a successful run. */
    if (runtime_is_hardware(&runtime) && cleanup_rc != ULAB_OK) {
        hardware_session_failed = 1;
    }

    /* Preparation errors and unsupported v2 contracts are not product failures. */
    if (scenario != NULL && ulab_streq(scenario->status, "xfail") &&
        rc != ULAB_OK && !preparation_failed && !hardware_session_failed &&
        scenario->version != ULAB_WEBAPP_SCHEMA_VER) {
        ulab_status("XFAIL", "%s failed as expected", scenario->name);
        rc = ULAB_OK;
    }

    report_set_final_rc(&report, rc);
    report_result(&report);
    report_close(&report);
    runtime_close(&runtime);
    if (bff_opened) {
        bff_close(&bff);
    }
    world_free(&world);
    model_free(&model);
    free(scenario);

    return rc;
}


static int runner_path_is_dir(const char *path) {
    struct stat st;

    if (stat(path, &st) != 0) {
        return 0;
    }
    return S_ISDIR(st.st_mode) ? 1 : 0;
}

static int runner_is_yaml(const char *path) {
    return ulab_ends(path, ".yaml") || ulab_ends(path, ".yml");
}

static int runner_tag_match(const char *tags, const char *want) {
    char needle[ULAB_MAX_REF + 4];

    if (want == NULL || want[0] == '\0') {
        return 1;
    }
    if (tags == NULL || tags[0] == '\0') {
        return 0;
    }
    if (strstr(tags, want) != NULL) {
        return 1;
    }
    snprintf(needle, sizeof(needle), " %s", want);
    return strstr(tags, needle) != NULL;
}

static int runner_matches_filters(const runner_opts_t *opts,
                                  const scenario_t *s) {
    if (opts->suite_filter[0] != '\0' &&
        !ulab_streq(opts->suite_filter, s->suite)) {
        return 0;
    }
    if (opts->priority_filter[0] != '\0' &&
        !ulab_streq(opts->priority_filter, s->priority)) {
        return 0;
    }
    if (opts->tag_filter[0] != '\0' &&
        !runner_tag_match(s->tags, opts->tag_filter)) {
        return 0;
    }
    if (opts->generated_only && !s->generated) {
        return 0;
    }
    return 1;
}

static int runner_child_run_id(char *out, size_t out_len,
                               const char *parent,
                               const char *child) {
    size_t parent_len;
    size_t child_len;
    size_t room;

    if (out == NULL || out_len == 0 || parent == NULL || child == NULL) {
        return ULAB_ERR;
    }

    parent_len = strlen(parent);
    child_len = strlen(child);

    if (parent_len + 1 + child_len + 1 > out_len) {
        return ULAB_ERR;
    }

    room = parent_len;
    memcpy(out, parent, room);
    out[room++] = '-';
    memcpy(out + room, child, child_len);
    out[room + child_len] = '\0';

    return ULAB_OK;
}

static int runner_run_file_if_match(const runner_opts_t *opts,
                                    const char *path,
                                    size_t *matched,
                                    size_t *failed) {
    runner_opts_t one;
    scenario_t *scenario;
    ulab_error_t err;

    if (!runner_is_yaml(path)) {
        return ULAB_OK;
    }

    if (workload_is_file(path)) {
        wl_config_t config;
        if (opts->provider[0] != '\0' || opts->hardware_config[0] != '\0') {
            fprintf(stderr, "%s: provider overrides and hardware config are not supported for workloads\n", path);
            (*failed)++;
            return ULAB_ERR;
        }
        if (opts->repo[0] == '\0' || strstr(opts->repo, "ukama") == NULL) {
            fprintf(stderr, "Missing --repo. Ukama repo root is MUST\n");
            (*failed)++;
            return ULAB_ERR;
        }
        memset(&err, 0, sizeof(err));
        if (wl_config_load(path, opts, &config, &err)) {
            fprintf(stderr, "%s: %s\n", path, err.msg);
            wl_config_free(&config);
            (*failed)++;
            return ULAB_ERR;
        }
        if (runner_matches_filters(opts, config.environment)) {
            one = *opts;
            ulab_copy(one.scenario_path, sizeof(one.scenario_path), path);
            if (opts->run_id[0] && runner_child_run_id(one.run_id,
                sizeof(one.run_id), opts->run_id, config.name)) {
                wl_config_free(&config); (*failed)++; return ULAB_ERR;
            }
            (*matched)++;
            if (workload_run(&one, 0) != ULAB_OK) (*failed)++;
        }
        wl_config_free(&config);
        return ULAB_OK;
    }

    scenario = calloc(1, sizeof(*scenario));
    if (scenario == NULL) {
        (*failed)++;
        return ULAB_ERR;
    }

    memset(&err, 0, sizeof(err));
    if (scenario_load(path, scenario, &err)) {
        fprintf(stderr, "%s: %s\n", path, err.msg);
        free(scenario);
        (*failed)++;
        return ULAB_ERR;
    }

    if (!runner_matches_filters(opts, scenario)) {
        free(scenario);
        return ULAB_OK;
    }

    one = *opts;
    ulab_copy(one.scenario_path, sizeof(one.scenario_path), path);
    if (opts->run_id[0] != '\0') {
        if (runner_child_run_id(one.run_id, sizeof(one.run_id), opts->run_id,
                                scenario->name[0] ? scenario->name :
                                                     "scenario") != ULAB_OK) {
            fprintf(stderr, "%s: run id too long\n", path);
            free(scenario);
            (*failed)++;
            return ULAB_ERR;
        }
    }

    free(scenario);

    (*matched)++;
    if (runner_validate_one(&one) != ULAB_OK) {
        (*failed)++;
    }

    return ULAB_OK;
}

static int runner_scan_dir(const runner_opts_t *opts,
                           const char *dir,
                           size_t *matched,
                           size_t *failed) {
    DIR *dp;
    struct dirent *de;
    int rc;

    dp = opendir(dir);
    if (dp == NULL) {
        fprintf(stderr, "unable to open scenario directory: %s\n", dir);
        return ULAB_ERR;
    }

    rc = ULAB_OK;
    while ((de = readdir(dp)) != NULL) {
        char path[ULAB_MAX_PATH];
        struct stat st;

        if (ulab_streq(de->d_name, ".") || ulab_streq(de->d_name, "..")) {
            continue;
        }
        if (snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) >=
            (int)sizeof(path)) {
            rc = ULAB_ERR;
            continue;
        }
        if (stat(path, &st) != 0) {
            rc = ULAB_ERR;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (runner_scan_dir(opts, path, matched, failed) != ULAB_OK) {
                rc = ULAB_ERR;
            }
        } else if (S_ISREG(st.st_mode)) {
            if (runner_run_file_if_match(opts, path, matched, failed) != ULAB_OK) {
                rc = ULAB_ERR;
            }
        }
    }

    closedir(dp);
    return rc;
}

int runner_validate(const runner_opts_t *opts) {
    size_t matched;
    size_t failed;
    int rc;

    if (!runner_path_is_dir(opts->scenario_path)) {
        return runner_validate_one(opts);
    }

    matched = 0;
    failed = 0;
    rc = runner_scan_dir(opts, opts->scenario_path, &matched, &failed);

    ulab_status("SUITE", "matched=%zu failed=%zu path=%s", matched, failed,
                opts->scenario_path);

    if (rc != ULAB_OK || failed != 0 || matched == 0) {
        return ULAB_ERR;
    }
    return ULAB_OK;
}
