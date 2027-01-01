/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef POWER_METRICS_H_
#define POWER_METRICS_H_

#include <stdint.h>
#include <jansson.h>

#include "metrics.h"

typedef struct {
    const char *name;
    const char *unit;
} PowerField;

/* Each agent supplies its unit rules. Discovery is optional. */
typedef struct PowerSource {
    const char *(*unit)(const char *key, const char *declared);
    bool (*dynamicKey)(const char *key);
    const char *dynamicHelp;
    bool allowFullName;
    bool requireCommOk;
} PowerSource;

int power_metrics_register(MetricsCatConfig *stat, const PowerSource *source);
int power_metrics_update(MetricsCatConfig *stat, const PowerSource *source,
                         metricAddFunc addFunc, const json_t *root,
                         int64_t startedMs);
int64_t power_metrics_now_ms(void);
void power_metrics_destroy(void);

/* Hold the lock across registry export and filtering of expired samples. */
int power_metrics_begin_export(void);
bool power_metrics_visible(const char *line);
void power_metrics_end_export(void);

#endif /* POWER_METRICS_H_ */
