/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <curl/curl.h>
#include <curl/easy.h>
#include <string.h>
#include <stdlib.h>
#include <jansson.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include "usys_log.h"

#include "httpStatus.h"
#include "jserdes.h"
#include "nodeInfo.h"
#include "server.h"

#define MAX_RESPONSE_SIZE 65536
#define CONNECT_TIMEOUT   10
#define REQUEST_TIMEOUT   30

static size_t response_callback(void *contents, size_t size, size_t nmemb,
                                void *userp) {

	size_t realsize = 0;
	Response *response = (Response *)userp;
	char *buffer = NULL;

	if (!size || nmemb > (MAX_RESPONSE_SIZE - response->size) / size) {
		return 0;
	}

	realsize = size * nmemb;
	buffer = realloc(response->buffer, response->size + realsize + 1);
	if (!buffer) {
		return 0;
	}

	response->buffer = buffer;
	memcpy(&(response->buffer[response->size]), contents, realsize);
	response->size += realsize;
	response->buffer[response->size] = 0; /* Null terminate. */

	return realsize;
}

static long send_request_to_server(char *url, Response *response) {

	long resCode=0;
	CURL *curl=NULL;
	CURLcode res = CURLE_OK;
	struct curl_slist *headers=NULL;

	curl_global_init(CURL_GLOBAL_ALL);
	curl = curl_easy_init();
	if (curl == NULL) {
		curl_global_cleanup();
		return resCode;
	}

	headers = curl_slist_append(headers, "Accept: application/json");
	headers = curl_slist_append(headers, "charset: utf-8");

	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "GET");
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, response_callback);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void *)response);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "bootstrap/0.1");
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, (long)CONNECT_TIMEOUT);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long)REQUEST_TIMEOUT);

	res = curl_easy_perform(curl);

	if (res != CURLE_OK) {
		log_error("Error sending request to server at URL %s: %s", url,
				  curl_easy_strerror(res));
	} else {
		/* get status code */
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resCode);
	}

	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	curl_global_cleanup();

	return resCode;
}

static int process_response_from_server(char *response, ServerInfo *server) {

	int ret=FALSE;
	json_t *json=NULL;

	if (response == NULL) return FALSE;

	json = json_loads(response, JSON_REJECT_DUPLICATES, NULL);

	if (!json) {
		log_error("Can not load str into JSON object. Str: %s", response);
		goto done;
	}

	ret = deserialize_server_info(server, json);
	if (ret==FALSE) {
		log_error("Deserialization failed for response: %s", response);
		goto done;
	}

	ret = TRUE;

 done:
	json_decref(json);
	return ret;
}

static int send_request_to_init(char *remoteServer, int remotePort,
                                char *uuid, ServerInfo *server) {

	int ret=FALSE, respCode=0;
	int len = 0;
	Response response = {NULL, 0};
	char url[MAX_GET_URL_LEN] = {0};

	if (remoteServer == NULL || uuid == NULL) return FALSE;

    /* Create URL + request */
	len = snprintf(url, sizeof(url), "http://%s:%d/%s/%s/%s",
				   remoteServer, remotePort, API_VERSION, EP_NODES, uuid);
	if (len <= 0 || (size_t)len >= sizeof(url)) {
		return FALSE;
	}

    respCode = send_request_to_server(url, &response);

    switch(respCode) {
    case HttpStatus_OK:
		if (process_response_from_server(response.buffer, server)) {
			log_debug_server(server);
			log_debug("Recevied server IP: %s", server->IP);
		} else {
			log_error("Unable to receive proper server info from bootstrap: %s",
					  remoteServer);
			goto done;
		}
        ret=TRUE;
        break;
    case HttpStatus_NotFound:
        log_debug("NodeID: %s not found on server: %s", uuid, remoteServer);
        ret=-1;
        break;
    default:
        if (respCode) {
            log_error("Error sending request to init %s. Error: %s",
                      url, HttpStatusStr(respCode));
        } else {
            log_error("Error sending request to init %s", url);
        }
        ret=FALSE;
        break;
    }

 done:
	if (response.buffer) free(response.buffer);

	return ret;
}

int send_request_to_init_with_exponential_backoff(char *remoteServer,
                                                  int remotePort,
                                                  char *uuid,
                                                  ServerInfo *server) {

    int delay = 1;
    int interval = 0;

    if (!remoteServer || remotePort <= 0 || !uuid || !server) {
        return FALSE;
    }
    srand(time(NULL));

    while (send_request_to_init(remoteServer, remotePort, uuid, server)
           != TRUE) {
        interval = rand() % delay + 1;
        usys_log_error("Retrying bootstrap in %d seconds", interval);
        sleep(interval);
        delay *= 2;
        if (delay > MAX_BACKOFF) {
            delay = MAX_BACKOFF;
        }
    }

    return TRUE;
}

void free_server_info(ServerInfo *server) {

	if (server == NULL) return;

	if (server->IP)   free(server->IP);
	if (server->cert) free(server->cert);
	if (server->org)  free(server->org);
}

void log_debug_server(ServerInfo *server) {

	if (server == NULL) return;

	if (server->IP) {
		log_debug("server IP: %s", server->IP);
	}

	if (server->cert) {
		log_debug("server cert: %s", server->cert);
	}

	if (server->org) {
		log_debug("node org: %s", server->org);
	}
}
