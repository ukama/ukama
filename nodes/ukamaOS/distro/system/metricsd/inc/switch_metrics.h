/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCH_METRICS_H_
#define SWITCH_METRICS_H_

#include <stdint.h>
#include <jansson.h>

#include "metrics.h"

/* Register the configured switch series before the exporter starts. */
int switch_metrics_register(MetricsCatConfig *stat);
void switch_metrics_destroy(void);
int64_t switch_metrics_now_ms(void);
int switch_metrics_update(MetricsCatConfig *stat, metricAddFunc addFunc,
                          const json_t *root, int64_t startedMs);

/* Hold the same lock across the registry bridge and stale sample filter. */
int switch_metrics_begin_export(void);
bool switch_metrics_visible(const char *line);
void switch_metrics_end_export(void);

#endif
