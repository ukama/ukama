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
#include <unistd.h>
#include "runtime_hardware.h"
#include "util.h"

static int script_calls;
static int script(void *ctx, const char *name, const char *args, ulab_error_t *err) {
    (void)ctx;
    (void)name;
    (void)args;
    (void)err;
    script_calls++;
    return ULAB_OK;
}

int main(int argc, char **argv) {
    hardware_config_t config;
    runtime_t rt = {0};
    world_t world = {0};
    ue_t ues[2];
    size_t indices[] = {0, 1};
    selector_result_t selected = {0};
    ulab_error_t err = {{0}}, cleanup = {{0}};
    int rc = ULAB_ERR;
    int cleanup_rc;
    int virtual_mode;
    if (argc != 4)
        return 2;
    memset(ues, 0, sizeof(ues));
    virtual_mode = ulab_streq(argv[3], "virtual");
    if (hardware_config_load(argv[1], &config, &err))
        goto done;
    config.command_timeout_seconds = 1;
    config.operation_timeout_seconds = 4;
    world.site_count = ulab_streq(argv[3], "backend") ? 0 : 1;
    world.ues = ues;
    world.ue_count = 2;
    ues[0].hardware_slot = 1;
    ues[1].hardware_slot = 2;
    ulab_copy(ues[0].ref, sizeof(ues[0].ref), "ue-000001");
    ulab_copy(ues[1].ref, sizeof(ues[1].ref), "ue-000002");
    selected.idx = indices;
    selected.count = 2;
    runtime_init(&rt, virtual_mode ? "virtual" : "hardware", "/no-scripts", argv[2], "");
    rt.execute = script;
    if (virtual_mode) {
        rc = runtime_generate_traffic(&rt, &world, &selected, 100, 0, &err);
        goto done;
    }
    if (hardware_runtime_open(&rt, &config, &world, &err))
        goto done;
    if (!world.site_count) {
        rc = hardware_runtime_healthy(&rt, &err);
        goto done;
    }
    if (runtime_ensure_network(&rt, &err) ||
        runtime_build_and_start_sites(NULL, &rt, &world, &err) || runtime_ensure_media(&rt, &err) ||
        runtime_ensure_media(&rt, &err) ||
        runtime_build_and_start_ues(NULL, &rt, &world, &selected, &err))
        goto done;
    if (ulab_streq(argv[3], "lease")) {
        sleep(3);
        rc = hardware_runtime_healthy(&rt, &err);
        goto done;
    }
    setenv("ULAB_UE_ATTACH_TIMEOUT", "2", 1);
    if (runtime_wait_ues_attached(&rt, &world, &selected, &err) ||
        runtime_verify_ue_sessions(&rt, &world, &selected, &err) ||
        runtime_generate_traffic(&rt, &world, &selected, 100, 0, &err) ||
        runtime_detach_selected_ues(&rt, &world, &selected, &err) ||
        runtime_wait_ues_detached(&rt, &world, &selected, &err))
        goto done;
    rc = ULAB_OK;
done:
    if (!virtual_mode) {
        (void)hardware_runtime_cleanup_ues(&rt, &world, NULL, &cleanup);
        cleanup_rc = hardware_runtime_cleanup(&rt, &cleanup);
        if (cleanup_rc && !rc) {
            rc = cleanup_rc;
            err = cleanup;
        }
    }
    printf("rc=%d scripts=%d %s\n", rc, script_calls, err.msg);
    runtime_close(&rt);
    return rc ? 1 : 0;
}
