/* SPDX-License-Identifier: MPL-2.0
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <assert.h>
#include <stdlib.h>
#include <time.h>

/* Exercise the production event and check without the rest of the runner. */
#include "../../src/check_console.c"
#include "../../src/event_bff.c"

static json_t *fixture;
static json_t *sent;
static int saved_duration;

static int transport(void *ctx, const char *operation, const char *query,
                     const char *variables, json_t **response,
                     ulab_error_t *err) {
    (void)ctx;
    (void)query;

    json_decref(sent);
    sent = json_loads(variables, 0, NULL);
    assert(sent != NULL);

    if (ulab_streq(operation, "setUpdateWindow")) {
        json_t *window;

        /* The backend answers with the window it stored. */
        window = json_deep_copy(json_object_get(sent, "data"));
        assert(window != NULL);
        if (saved_duration) {
            assert(json_object_set_new(window, "durationMinutes",
                                       json_integer(saved_duration)) == 0);
        }
        *response = json_pack("{s:{s:o}}", "data", "setUpdateWindow", window);
        assert(*response != NULL);
        return ULAB_OK;
    }

    if (fixture == NULL) {
        snprintf(err->msg, sizeof(err->msg), "transport failed");
        return ULAB_ERR;
    }
    *response = json_incref(fixture);
    return ULAB_OK;
}

static void run_response(const char *status, int done, int failed) {
    json_decref(fixture);
    if (status == NULL) {
        fixture = json_pack("{s:{s:n}}", "data", "getLatestUpdateRun");
    } else {
        fixture = json_pack(
            "{s:{s:{s:s,s:s,s:s,s:s,s:[{s:s,s:i,s:i,s:i,s:i,s:i}]}}}",
            "data", "getLatestUpdateRun", "id", "run-1", "status", status,
            "windowStart", "2026-12-30T01:00:00Z",
            "windowEnd", "2026-12-30T03:00:00Z", "apps",
            "name", "example", "pending", 0, "sent", 0, "inProgress", 0,
            "done", done, "failed", failed);
    }
    assert(fixture != NULL);
}

static void clock_text(time_t when, char *out, size_t len) {
    struct tm utc;

    assert(gmtime_r(&when, &utc) != NULL);
    assert(strftime(out, len, "%H:%M", &utc) > 0);
}

int main(void) {
    network_t network = {.ref = "net-001", .bff_id = "network-1"};
    world_t world = {.networks = &network, .network_count = 1};
    bff_client_t client = {.transport = transport};
    event_ctx_t events = {.world = &world, .bff = &client};
    check_ctx_t checks = {.world = &world, .bff = &client};
    event_spec_t event = {.type = EVT_SET_UPDATE_WINDOW,
                          .duration_minutes = 120,
                          .networks = {.kind = SEL_REF, .value = "net-001"}};
    check_spec_t check = {.type = CHECK_UPDATE_RUN_STATUS_EQUALS,
                          .status = "done",
                          .networks = {.kind = SEL_ALL},
                          .timeout_seconds = 30, .poll_seconds = 1};
    check_result_t result = {0};
    ulab_error_t err = {0};
    json_t *data;
    const char *start;
    char before[8];
    char after[8];
    time_t began;

    clock_text(time(NULL), before, sizeof(before));
    assert(event_bff(&events, &event, &err) == ULAB_OK);
    clock_text(time(NULL), after, sizeof(after));
    data = json_object_get(sent, "data");
    start = json_string_value(json_object_get(data, "startTime"));
    assert(ulab_streq(start, before) || ulab_streq(start, after));
    assert(ulab_streq(json_string_value(json_object_get(data, "networkId")),
                      "network-1"));
    assert(ulab_streq(json_string_value(json_object_get(data, "timezone")),
                      "UTC"));
    assert(json_is_true(json_object_get(data, "enabled")));
    assert(json_integer_value(json_object_get(data, "durationMinutes")) == 120);
    assert(json_array_size(json_object_get(data, "days")) == 7);

    event.active = 0;
    event.has_active = 1;
    assert(event_bff(&events, &event, &err) == ULAB_OK);
    assert(json_is_false(json_object_get(json_object_get(sent, "data"),
                                         "enabled")));

    /* A window the backend stored differently must not pass as saved. */
    saved_duration = 60;
    assert(event_bff(&events, &event, &err) == ULAB_ERR);
    saved_duration = 0;

    ulab_copy(event.networks.value, sizeof(event.networks.value), "net-404");
    assert(event_bff(&events, &event, &err) == ULAB_ERR);

    run_response("done", 3, 0);
    assert(check_console(&checks, &check, &result, &err) == ULAB_OK &&
           result.passed);

    /* A run that ended in another status fails at once, not at the timeout. */
    run_response("not_started", 0, 0);
    began = time(NULL);
    assert(check_console(&checks, &check, &result, &err) == ULAB_OK &&
           !result.passed);
    assert(time(NULL) - began < 10);

    check.timeout_seconds = 1;
    run_response("updating", 1, 0);
    assert(check_console(&checks, &check, &result, &err) == ULAB_OK &&
           !result.passed);
    run_response(NULL, 0, 0);
    assert(check_console(&checks, &check, &result, &err) == ULAB_OK &&
           !result.passed);

    check.status[0] = '\0';
    assert(check_console(&checks, &check, &result, &err) == ULAB_ERR);

    json_decref(fixture);
    fixture = NULL;
    ulab_copy(check.status, sizeof(check.status), "done");
    assert(check_console(&checks, &check, &result, &err) == ULAB_ERR);

    json_decref(sent);
    puts("PASS update window: saved window, run status and errors");
    return 0;
}
