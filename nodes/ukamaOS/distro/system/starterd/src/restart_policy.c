/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "restart_policy.h"

static void reset_restarts(App *app) {

    app->restartCount = 0;
    app->restartExhausted = false;
    app->nextBackoffSec = 1;
    app->stableSince = 0;
}

int restart_policy_next_delay(Config *config, App *app, time_t now) {

    int delay = 0;

    (void)now;
    if (!config || !app) {
        return 0;
    }

    delay = app->nextBackoffSec;
    if (delay <= 0) {
        delay = 1;
    }
    if (delay > config->restartMaxBackoffSec) {
        delay = config->restartMaxBackoffSec;
    }
    return delay;
}

void restart_policy_on_start(Config *config, App *app, time_t now) {

    if (!config || !app) {
        return;
    }

    /* Automatic starts are blocked once the limit is reached. */
    if (app->restartExhausted) {
        reset_restarts(app);
    }
    app->lastStartTime = now;
    app->stableSince = 0;
}

/* A hung process can outlive the reset window without a single reply. */
void restart_policy_on_check(Config *config, App *app, time_t now, bool alive) {

    if (!alive) {
        app->stableSince = 0;
        return;
    }
    if (!app->stableSince) {
        app->stableSince = now;
    }
    if (now - app->stableSince >= config->restartStableResetSec) {
        reset_restarts(app);
    }
}

void restart_policy_on_exit(Config *config, App *app, time_t now) {

    if (!config || !app) {
        return;
    }

    app->lastExitTime = now;
    app->stableSince = 0;
    app->restartCount++;
    if (app->nextBackoffSec <= 0) {
        app->nextBackoffSec = 1;
    }
    if (app->nextBackoffSec > config->restartMaxBackoffSec / 2) {
        app->nextBackoffSec = config->restartMaxBackoffSec;
    } else {
        app->nextBackoffSec *= 2;
    }
}
