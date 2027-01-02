/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "config.h"
#include "power_metrics.h"

#define POWER_METRIC_NAME_LEN 128
#define POWER_FQNAME_LEN      256
#define POWER_UNIT_LEN         32

typedef struct {
    KPIConfig kpi;
    PromRegistry registry;
    char name[POWER_FQNAME_LEN];
    char desc[POWER_FQNAME_LEN + 16];
} DynamicKpi;

typedef struct PowerGauge {
    const MetricsCatConfig *owner;
    KPIConfig *kpi;
    DynamicKpi *dynamic;
    char key[POWER_METRIC_NAME_LEN];
    char unit[POWER_UNIT_LEN];
    char validName[POWER_FQNAME_LEN + 16];
    char ageName[POWER_FQNAME_LEN + 16];
    prom_gauge_t *validGauge;
    prom_gauge_t *ageGauge;
    int64_t observedMs;
    int64_t receivedMs;
    int64_t initialAgeMs;
    int64_t maxAgeMs;
    bool valid;
    struct PowerGauge *next;
} PowerGauge;

static PowerGauge *gauges = NULL;
static pthread_mutex_t gaugeMutex = PTHREAD_MUTEX_INITIALIZER;

int64_t power_metrics_now_ms(void) {

    struct timespec now = {0};

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return -1;
    }

    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool ends_with(const char *name, const char *suffix) {

    size_t len = strlen(name);
    size_t size = strlen(suffix);

    return len >= size && !strcasecmp(name + len - size, suffix);
}

static bool metric_key(const char *name, char *key, size_t size) {

    size_t i = 0;
    char c = 0;

    if (!name || !*name || strlen(name) >= size) {
        return false;
    }
    for (i = 0; name[i]; i++) {
        c = name[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        } else if ((c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '_') {
            return false;
        }
        key[i] = c;
    }
    key[i] = '\0';
    return true;
}

static bool build_prefix_from_config(const MetricsCatConfig *stat,
                                     char *prefix, size_t size) {

    const KPIConfig *kpi = NULL;
    size_t len = 0;
    int i = 0;

    /* Discover the prefix from the configuration even if the first
     * response contains only dynamically named measurements. */
    for (i = 0; i < stat->kpiCount; i++) {
        kpi = &stat->kpi[i];
        if (!kpi->fqname || !kpi->name || !*kpi->name ||
            !ends_with(kpi->fqname, kpi->name)) {
            continue;
        }
        len = strlen(kpi->fqname) - strlen(kpi->name);
        if (len >= size || (len && kpi->fqname[len - 1] != '_')) {
            continue;
        }
        memcpy(prefix, kpi->fqname, len);
        prefix[len] = '\0';
        return true;
    }
    return false;
}

static prom_gauge_t *register_gauge(const char *name, const char *help,
                                    const KPIConfig *kpi) {

    prom_gauge_t *gauge = NULL;

    gauge = prom_gauge_new(name, help, kpi->numLabels,
                           (const char **)kpi->labels);
    if (gauge && prom_collector_registry_register_metric(gauge) != 0) {
        prom_gauge_destroy(gauge);
        return NULL;
    }
    return gauge;
}

static PowerGauge *find_gauge(const MetricsCatConfig *stat, const char *key) {

    PowerGauge *gauge = NULL;

    for (gauge = gauges; gauge; gauge = gauge->next) {
        if (gauge->owner == stat && !strcmp(gauge->key, key)) {
            return gauge;
        }
    }
    return NULL;
}

static int register_series(MetricsCatConfig *stat, KPIConfig *kpi,
                           DynamicKpi *dynamic, const char *key,
                           const char *unit) {

    PowerGauge *gauge = NULL;

    gauge = calloc(1, sizeof(*gauge));
    if (!gauge) {
        return RETURN_NOTOK;
    }
    gauge->owner = stat;
    gauge->kpi = kpi;
    gauge->dynamic = dynamic;
    gauge->receivedMs = -1;
    snprintf(gauge->key, sizeof(gauge->key), "%s", key);
    snprintf(gauge->unit, sizeof(gauge->unit), "%s", unit);
    snprintf(gauge->validName, sizeof(gauge->validName), "%s_valid",
             kpi->fqname);
    snprintf(gauge->ageName, sizeof(gauge->ageName), "%s_age_ms",
             kpi->fqname);
    gauge->validGauge = register_gauge(gauge->validName,
                                      "One for a current sample", kpi);
    gauge->ageGauge = register_gauge(gauge->ageName,
                                     "Last good age in ms or -1", kpi);
    if (!gauge->validGauge || !gauge->ageGauge) {
        free(gauge);
        return RETURN_NOTOK;
    }
    gauge->next = gauges;
    gauges = gauge;
    return RETURN_OK;
}

int power_metrics_register(MetricsCatConfig *stat, const PowerSource *source) {

    int i = 0;
    KPIConfig *kpi = NULL;
    char key[POWER_METRIC_NAME_LEN] = {0};
    const char *unit = NULL;

    if (!stat || !stat->kpi || stat->kpiCount < 1 ||
        !source || !source->unit) {
        return RETURN_NOTOK;
    }
    for (i = 0; i < stat->kpiCount; i++) {
        kpi = &stat->kpi[i];
        if (!metric_key(kpi->name, key, sizeof(key))) {
            continue;
        }
        /* A duplicate alias has no registry entry of its own. */
        if (!kpi->registry) {
            continue;
        }

        unit = source->unit(key, kpi->unit);
        if (!unit || strlen(unit) >= POWER_UNIT_LEN) {
            continue;
        }
        if (!kpi->fqname || strlen(kpi->fqname) >= POWER_FQNAME_LEN ||
            kpi->type != METRICTYPE_GAUGE ||
            register_series(stat, kpi, NULL, key, unit) != RETURN_OK) {
            return RETURN_NOTOK;
        }
    }

    return RETURN_OK;
}

/* Only the registry owns the Prometheus objects. The dynamic wrapper
 * embeds its own PromRegistry and survives until the registry stops. */
void power_metrics_destroy(void) {

    PowerGauge *next = NULL;

    while (gauges) {
        next = gauges->next;
        free(gauges->dynamic);
        free(gauges);
        gauges = next;
    }
}

static const char *string_field(const json_t *item, const char *key) {

    const json_t *value = json_object_get(item, key);
    const char *text = json_string_value(value);

    return text && strlen(text) == json_string_length(value) ? text : NULL;
}

static bool matches(const json_t *metric, const char *key, const char *text) {

    const char *actual = string_field(metric, key);

    return actual && strcmp(actual, text) == 0;
}

static json_t *index_samples(const json_t *root) {

    const json_t *array = json_object_get(root, "metrics");
    json_t *item = NULL;
    json_t *index = NULL;
    char key[POWER_METRIC_NAME_LEN] = {0};
    size_t i = 0;

    if (!json_is_array(array)) {
        return NULL;
    }

    index = json_object();
    if (!index) {
        return NULL;
    }
    for (i = 0; i < json_array_size(array); i++) {
        item = json_array_get(array, i);
        if (!metric_key(string_field(item, "name"), key, sizeof(key))) {
            continue;
        }
        /* A duplicate invalidates this key, including a third occurrence. */
        if (json_object_get(index, key)) {
            item = json_null();
        }
        if (json_object_set(index, key, item) != 0) {
            json_decref(index);
            return NULL;
        }
    }
    return index;
}

static bool read_sample(const json_t *item, const char *unit,
                        int64_t transitMs, double *value,
                        int64_t *ageMs, int64_t *maxAgeMs) {

    const json_t *number = json_object_get(item, "value");
    const json_t *observed = json_object_get(item, "observed_ms");
    const json_t *age = json_object_get(item, "age_ms");
    const json_t *limit = json_object_get(item, "max_age_ms");

    if (!matches(item, "quality", "valid") ||
        !matches(item, "unit", unit) ||
        !json_is_number(number) || !json_is_integer(observed) ||
        json_integer_value(observed) <= 0 ||
        !json_is_integer(age) || !json_is_integer(limit)) {
        return false;
    }

    *value = json_number_value(number);
    *ageMs = json_integer_value(age);
    *maxAgeMs = json_integer_value(limit);
    return isfinite(*value) && transitMs >= 0 && *ageMs >= 0 &&
           *maxAgeMs > *ageMs && transitMs < *maxAgeMs - *ageMs;
}

static int64_t sample_age(const PowerGauge *gauge, int64_t nowMs) {

    int64_t elapsedMs = 0;

    if (gauge->receivedMs < 0 || nowMs < gauge->receivedMs) {
        return -1;
    }

    elapsedMs = nowMs - gauge->receivedMs;
    if (elapsedMs > INT64_MAX - gauge->initialAgeMs) {
        return -1;
    }
    return gauge->initialAgeMs + elapsedMs;
}

static int register_dynamic(MetricsCatConfig *stat, const char *prefix,
                            const char *key, const char *unit,
                            const char *help) {

    DynamicKpi *dyn = NULL;
    PowerGauge *other = NULL;
    KPIConfig *kpi = NULL;
    int len = 0;
    int i = 0;

    dyn = calloc(1, sizeof(*dyn));
    if (!dyn) {
        return RETURN_NOTOK;
    }
    len = snprintf(dyn->name, sizeof(dyn->name), "%s%s", prefix, key);
    if (len < 0 || (size_t)len >= sizeof(dyn->name)) {
        free(dyn);
        return RETURN_NOTOK;
    }

    /* Never invoke libprom's fatal must-register path on a wire name. */
    for (i = 0; i < stat->kpiCount; i++) {
        if (stat->kpi[i].fqname && !strcmp(stat->kpi[i].fqname, dyn->name)) {
            free(dyn);
            return RETURN_OK;
        }
    }
    for (other = gauges; other; other = other->next) {
        if (!strcmp(other->kpi->fqname, dyn->name)) {
            free(dyn);
            return RETURN_NOTOK;
        }
    }
    snprintf(dyn->desc, sizeof(dyn->desc), "%s %s", help, dyn->name);
    kpi = &dyn->kpi;
    kpi->name = dyn->name;
    kpi->fqname = dyn->name;
    kpi->desc = dyn->desc;
    kpi->type = METRICTYPE_GAUGE;
    kpi->registry = &dyn->registry;
    kpi->registry->gauge = register_gauge(dyn->name, dyn->desc, kpi);
    if (!kpi->registry->gauge ||
        register_series(stat, kpi, dyn, key, unit) != RETURN_OK) {
        free(dyn);
        return RETURN_NOTOK;
    }
    return RETURN_OK;
}

static int discover_metrics(MetricsCatConfig *stat, const PowerSource *source,
                            json_t *samples, int64_t transitMs) {

    char prefix[POWER_FQNAME_LEN] = {0};
    const char *key = NULL;
    const char *unit = NULL;
    json_t *item = NULL;
    int64_t ageMs = 0;
    int64_t maxAgeMs = 0;
    double value = 0;
    int ret = RETURN_OK;

    if (!build_prefix_from_config(stat, prefix, sizeof(prefix))) {
        return RETURN_OK;
    }

    json_object_foreach(samples, key, item) {
        if (!source->dynamicKey(key) || find_gauge(stat, key)) {
            continue;
        }
        unit = source->unit(key, string_field(item, "unit"));
        if (!unit || strlen(unit) >= POWER_UNIT_LEN ||
            !read_sample(item, unit, transitMs, &value, &ageMs, &maxAgeMs)) {
            continue;
        }
        if (register_dynamic(stat, prefix, key, unit,
                             source->dynamicHelp) != RETURN_OK) {
            ret = RETURN_NOTOK;
        }
    }
    return ret;
}

int power_metrics_update(MetricsCatConfig *stat, const PowerSource *source,
                         metricAddFunc addFunc, const json_t *root,
                         int64_t startedMs) {

    json_t *samples = NULL;
    const json_t *item = NULL;
    PowerGauge *gauge = NULL;
    int64_t nowMs = 0;
    int64_t transitMs = -1;
    int64_t ageMs = 0;
    int64_t observedMs = 0;
    int64_t previousAgeMs = 0;
    int64_t maxAgeMs = 0;
    double value = 0;
    int ret = RETURN_OK;

    if (!stat || !stat->kpi || !addFunc || !source || !source->unit ||
        (source->dynamicKey && !source->dynamicHelp)) {
        return RETURN_NOTOK;
    }

    if (!source->requireCommOk ||
        json_is_true(json_object_get(root, "comm_ok"))) {
        samples = index_samples(root);
    }

    pthread_mutex_lock(&gaugeMutex);
    nowMs = power_metrics_now_ms();
    if (startedMs >= 0 && nowMs >= startedMs && samples) {
        if (source->dynamicKey) {
            ret = discover_metrics(stat, source, samples, nowMs - startedMs);
            nowMs = power_metrics_now_ms();
        }
        if (nowMs >= startedMs) {
            transitMs = nowMs - startedMs;
        }
    }
    if (transitMs < 0) {
        ret = RETURN_NOTOK;
    }

    /* Invalidate this source's missing readings on every update. */
    for (gauge = gauges; gauge; gauge = gauge->next) {
        if (gauge->owner != stat) {
            continue;
        }
        gauge->valid = false;
        if (transitMs < 0) {
            continue;
        }
        item = json_object_get(samples, gauge->key);
        if (!item && source->allowFullName) {
            item = json_object_get(samples, gauge->kpi->fqname);
        }
        if (!item || !read_sample(item, gauge->unit, transitMs,
                                  &value, &ageMs, &maxAgeMs)) {
            continue;
        }
        ageMs += transitMs;
        observedMs = json_integer_value(json_object_get(item, "observed_ms"));
        if (gauge->observedMs == observedMs) {
            /* Cached replies cannot move the same observation's deadline. */
            previousAgeMs = sample_age(gauge, nowMs);
            if (previousAgeMs < 0 || previousAgeMs >= gauge->maxAgeMs) {
                continue;
            }
            if (previousAgeMs > ageMs) {
                ageMs = previousAgeMs;
            }
            if (gauge->maxAgeMs < maxAgeMs) {
                maxAgeMs = gauge->maxAgeMs;
            }
            if (ageMs >= maxAgeMs) {
                continue;
            }
        }

        if (addFunc(gauge->kpi, &value) != RETURN_OK) {
            ret = RETURN_NOTOK;
            continue;
        }
        gauge->observedMs = observedMs;
        gauge->receivedMs = nowMs;
        gauge->initialAgeMs = ageMs;
        gauge->maxAgeMs = maxAgeMs;
        gauge->valid = true;
    }
    pthread_mutex_unlock(&gaugeMutex);
    json_decref(samples);
    return ret;
}

/* Recheck expiry on every Prometheus scrape, even if collection stalls. */
int power_metrics_begin_export(void) {

    PowerGauge *gauge = NULL;
    int64_t nowMs = 0;
    int64_t ageMs = -1;
    const char **labels = NULL;

    pthread_mutex_lock(&gaugeMutex);
    nowMs = power_metrics_now_ms();
    for (gauge = gauges; gauge; gauge = gauge->next) {
        ageMs = sample_age(gauge, nowMs);
        if (ageMs < 0 || ageMs >= gauge->maxAgeMs) {
            gauge->valid = false;
        }
        labels = (const char **)gauge->kpi->labels;
        if (prom_gauge_set(gauge->validGauge, gauge->valid ? 1.0 : 0.0,
                           labels) != 0 ||
            prom_gauge_set(gauge->ageGauge, (double)ageMs, labels) != 0) {
            pthread_mutex_unlock(&gaugeMutex);
            return RETURN_NOTOK;
        }
    }
    return RETURN_OK;
}

/* The registry retains its last gauge value on a failed or absent sample.
 * Suppress that line while preserving HELP, TYPE and companion gauges. */
bool power_metrics_visible(const char *line) {

    PowerGauge *gauge = NULL;
    size_t len = 0;

    if (line[0] == '#') {
        return true;
    }
    len = strcspn(line, " \t{");
    for (gauge = gauges; gauge; gauge = gauge->next) {
        if (strlen(gauge->kpi->fqname) == len &&
            memcmp(gauge->kpi->fqname, line, len) == 0) {
            return gauge->valid;
        }
    }

    return true;
}

void power_metrics_end_export(void) {

    pthread_mutex_unlock(&gaugeMutex);
}
