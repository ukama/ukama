/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <curl/curl.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>

#include "alarms.h"
#include "batteryd.h"
#include "web_client.h"

static size_t discard(char *data, size_t size, size_t count, void *context) {

    (void)data;
    (void)context;
    return size * count;
}

static bool deliver(const Config *config, const AlarmEvent *event) {

    const char *name = alarm_name(event->index);
    const char *severity = event->active ? alarm_severity(event->index) : "ok";
    char url[96] = {0};
    json_t *body = NULL;
    char *text = NULL;
    CURL *curl = NULL;
    struct curl_slist *headers = NULL;
    long code = 0;
    bool ok = false;

    snprintf(url, sizeof(url), "http://127.0.0.1:%d/notify/v1/event/",
             config->notifyPort);
    body = json_pack("{s:s,s:s,s:s,s:s,s:s}",
                     "service", SERVICE_NAME,
                     "node_id", config->nodeId,
                     "type", name,
                     "severity", severity,
                     "message", event->active ? name : "Cleared");
    if (!body) {
        return false;
    }
    text = json_dumps(body, JSON_COMPACT);
    json_decref(body);
    headers = curl_slist_append(NULL, "Content-Type: application/json");
    curl = curl_easy_init();
    if (text && headers && curl &&
        !curl_easy_setopt(curl, CURLOPT_URL, url) &&
        !curl_easy_setopt(curl, CURLOPT_PROXY, "") &&
        !curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) &&
        !curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 1000L) &&
        !curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) &&
        !curl_easy_setopt(curl, CURLOPT_POSTFIELDS, text) &&
        !curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard) &&
        curl_easy_perform(curl) == CURLE_OK &&
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code) == CURLE_OK) {
        ok = code == 200 || code == 202;
    }
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    free(text);
    return ok;
}

static void *send_events(void *arg) {

    Notifications *client = arg;
    AlarmEvent event = {0};

    pthread_mutex_lock(&client->lock);
    while (!client->stopping) {
        if (!client->count) {
            pthread_cond_wait(&client->ready, &client->lock);
            continue;
        }
        event = client->events[client->first];
        client->first = (client->first + 1) % QUEUE_SIZE;
        client->count--;
        pthread_mutex_unlock(&client->lock);
        if (!deliver(client->config, &event)) {
            atomic_fetch_add(&client->failed, 1);
        }
        pthread_mutex_lock(&client->lock);
    }
    pthread_mutex_unlock(&client->lock);
    return NULL;
}

int notifications_start(Notifications *client, const Config *config) {

    atomic_init(&client->failed, 0);
    atomic_init(&client->dropped, 0);
    if (config->notifyPort <= 0) {
        return 0;
    }
    client->config = config;
    if (pthread_mutex_init(&client->lock, NULL)) {
        return -1;
    }
    if (pthread_cond_init(&client->ready, NULL)) {
        pthread_mutex_destroy(&client->lock);
        return -1;
    }
    if (pthread_create(&client->worker, NULL, send_events, client)) {
        pthread_cond_destroy(&client->ready);
        pthread_mutex_destroy(&client->lock);
        return -1;
    }
    client->enabled = true;
    return 0;
}

void notifications_queue(void *context, uint32_t changed, uint32_t active) {

    Notifications *client = context;
    unsigned index = 0;
    unsigned tail = 0;

    if (!client->enabled) {
        return;
    }
    pthread_mutex_lock(&client->lock);
    for (index = 0; alarm_name(index); index++) {
        if (!(changed & (1u << index))) {
            continue;
        }
        if (client->count == QUEUE_SIZE) {
            atomic_fetch_add(&client->dropped, 1);
            continue;
        }
        tail = (client->first + client->count) % QUEUE_SIZE;
        client->events[tail].index = index;
        client->events[tail].active = (active & (1u << index)) != 0;
        client->count++;
    }
    pthread_cond_signal(&client->ready);
    pthread_mutex_unlock(&client->lock);
}

void notifications_stop(Notifications *client) {

    if (!client->enabled) {
        return;
    }
    pthread_mutex_lock(&client->lock);
    client->stopping = true;
    pthread_cond_signal(&client->ready);
    pthread_mutex_unlock(&client->lock);
    pthread_join(client->worker, NULL);
    pthread_cond_destroy(&client->ready);
    pthread_mutex_destroy(&client->lock);
    client->enabled = false;
}
