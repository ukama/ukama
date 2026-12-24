/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <string.h>
#include <jansson.h>

#include "usys_log.h"

#include "jserdes.h"
#include "nodeInfo.h"

static void log_json(json_t *json);
static int get_json_entry(json_t *json, char *key, json_type type,
						  char **strValue, int *intValue);
/*
 * log_json --
 *
 */
static void log_json(json_t *json) {

	char *str = NULL;

	str = json_dumps(json, 0);
	if (str) {
		usys_log_debug("json str: %s", str);
		free(str);
	}
}

/*
 * get_json_entry --
 *
 */
static int get_json_entry(json_t *json, char *key, json_type type,
						  char **strValue, int *intValue) {

	json_t *jEntry=NULL;

	if (json == NULL || key == NULL) return FALSE;

	jEntry = json_object_get(json, key);
	if (!jEntry || json_typeof(jEntry) != type) {
		log_error("Missing or invalid %s in json", key);
		return FALSE;
	}

	if (type == JSON_STRING) {
		*strValue = strdup(json_string_value(jEntry));
		return *strValue != NULL;
	} else if (type == JSON_INTEGER) {
		*intValue = json_integer_value(jEntry);
	} else {
		log_error("Invalid type for json key-value: %d", type);
		return FALSE;
	}

	return TRUE;
}

/*
 * deserialize_node_info --
 *
 * {
 * "nodeInfo": {
 *   "UUID": "ukma-7001-tnode-sa03-1100",
 *   "name": "tNode",
 *   "type": 2,
 *   "partNumber": "LTE-BAND-3-0XXXX",
 *   "skew": "UK_TNODE-LTE-0001",
 *   "mac": "10:20:30:20:50:60",
 *   "prodSwVersion": {
 *     "major": 1,
 *     "minor": 1
 *   },
 *   "swVersion": {
 *     "major": 0,
 *     "minor": 0
 *   },
 *   "assemblyDate": "30-07-2020",
 *   "oemName": "SANMINA",
 *   "moduleCount": 3
 * }
 *}
 *
 */
int deserialize_node_info(NodeInfo **nodeInfo, json_t *json) {

	int ret=TRUE;
	json_t *jNodeInfo=NULL;

	if (json == NULL) return FALSE;

	log_json(json);
	
	jNodeInfo = json_object_get(json, JSON_NODE_INFO);

	if (jNodeInfo == NULL) {
		log_error("Missing mandatory %s from JSON", JSON_NODE_INFO);
		return FALSE;
	}

	*nodeInfo = (NodeInfo *)calloc(1, sizeof(NodeInfo));
	if (*nodeInfo == NULL) {
		log_error("Error allocating memory of size: %lu", sizeof(NodeInfo));
		return FALSE;
	}

	ret = get_json_entry(jNodeInfo, JSON_UUID, JSON_STRING,
						 &(*nodeInfo)->uuid, NULL);
	get_json_entry(jNodeInfo, JSON_NAME, JSON_STRING,
						  &(*nodeInfo)->name, NULL);
	get_json_entry(jNodeInfo, JSON_PART_NUMBER, JSON_STRING,
						  &(*nodeInfo)->partNumber, NULL);
	get_json_entry(jNodeInfo, JSON_SKEW, JSON_STRING,
						  &(*nodeInfo)->skew, NULL);
	get_json_entry(jNodeInfo, JSON_MAC, JSON_STRING,
						  &(*nodeInfo)->mac, NULL);
	get_json_entry(jNodeInfo, JSON_ASSEMBLY_DATE, JSON_STRING,
						  &(*nodeInfo)->assemblyDate, NULL);
	get_json_entry(jNodeInfo, JSON_OEM, JSON_STRING,
						  &(*nodeInfo)->oem, NULL);

	if (ret == FALSE) {
		log_error("Error deserializing node info");
		log_json(json);
		free_node_info(*nodeInfo);
		*nodeInfo = NULL;
	}

	return ret;
}

/*
 * deserialize_server_info --
 *
 * {
 *   "nodeId": "uk-sa2220-hnode-v0-dcf4",
 *   "orgName": "test",
 *   "ip": "192.168.0.1",
 *   "certificate": "aGVscG1lCg=="
 * }
 *
 */
int deserialize_server_info(ServerInfo *serverInfo, json_t *json) {

	const char *ip = json_string_value(json_object_get(json, JSON_IP));
	const char *org = json_string_value(json_object_get(json, JSON_ORG));
	const char *cert = NULL;
	ServerInfo info = {0};

	if (!serverInfo || !ip || !*ip || !org || !*org ||
		strpbrk(ip, ";\r\n") || strpbrk(org, "\r\n")) {
		return FALSE;
	}

	info.IP = strdup(ip);
	info.org = strdup(org);
	cert = json_string_value(json_object_get(json, JSON_CERTIFICATE));
	if (cert && *cert) {
		info.cert = strdup(cert);
	}
	if (!info.IP || !info.org || (cert && *cert && !info.cert)) {
		free_server_info(&info);
		return FALSE;
	}

	*serverInfo = info;
	return TRUE;
}
