/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2021-present, Ukama Inc.
 */

#ifndef AGENTS_H_
#define AGENTS_H_

#include "collector.h"
#include "config.h"
#include "metrics.h"
#include "usys_file.h"

extern const struct PowerSource switchdMetrics;
extern const struct PowerSource controllerdMetrics;
extern const struct PowerSource batteryMetrics;

extern const struct PowerSource switchdMetrics;
extern const struct PowerSource controllerdMetrics;

int fp_read_kpi_from_file(MetricsCatConfig *stat, metricAddFunc addFunc);
int sys_cpu_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int sys_gen_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int sys_mem_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int sys_net_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int sys_storage_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int sysfs_collect_kpi(MetricsCatConfig *stat, metricAddFunc addFunc);
int thermal_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int backhaul_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int battery_collect_stat(MetricsCatConfig *stat, metricAddFunc addFunc);
int controllerd_collect_stat(MetricsCatConfig *cfgStat,
                             metricAddFunc addFunc);
int switchd_collect_stat(MetricsCatConfig *cfgStat,
                         metricAddFunc addFunc);
int femd_collect_stat(MetricsCatConfig *cfgStat, metricAddFunc addFunc);
int power_collect_stat(MetricsCatConfig *cfgStat, metricAddFunc addFunc);

#endif /* AGENTS_H_ */
