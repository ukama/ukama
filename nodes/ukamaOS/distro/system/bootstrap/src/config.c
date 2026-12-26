/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>
#include <ctype.h>
#include <stdbool.h>

#include "usys_log.h"

#include "config.h"
#include "toml.h"

int parse_config(Config *config, toml_table_t *configData) {

	toml_datum_t nodedHost = {0};
	toml_datum_t meshConfig = {0};
	toml_datum_t remoteIPFile = {0};
	toml_datum_t nodeIDFile = {0};
	toml_datum_t orgFile = {0};

	/* sanity check */
	if (config == NULL) return FALSE;
	if (configData == NULL) return FALSE;

	nodeIDFile = toml_string_in(configData, NODE_ID_FILE);
	orgFile = toml_string_in(configData, ORG_FILE);
	config->nodeIDFile = nodeIDFile.ok ? nodeIDFile.u.s : NULL;
	config->orgFile = orgFile.ok ? orgFile.u.s : strdup(DEF_ORG_FILE);
	if (!config->orgFile || !*config->orgFile ||
		(config->nodeIDFile && !*config->nodeIDFile)) {
		usys_log_error("Invalid node-id-file or org-file");
		return FALSE;
	}

	/* Read the config data from the config.toml and load into Config. */
	/* noded-host */
	nodedHost = toml_string_in(configData, NODED_HOST);
	if (!nodedHost.ok) {
		usys_log_debug("[%s] is missing, setting to default: %s", NODED_HOST,
				  DEF_NODED_HOST);
		config->nodedHost = strdup(DEF_NODED_HOST);
	} else {
		config->nodedHost = strdup(nodedHost.u.s);
	}

	/* mesh-config */
	meshConfig = toml_string_in(configData, MESH_CONFIG);
	if (!meshConfig.ok) {
		usys_log_debug("[%s] is missing, setting to default: %s", MESH_CONFIG,
				  DEF_MESH_CONFIG);
		config->meshConfig = strdup(DEF_MESH_CONFIG);
	} else {
		config->meshConfig = strdup(meshConfig.u.s);
	}

	/* remote-IP-file */
	remoteIPFile = toml_string_in(configData, REMOTE_IP_FILE);
	if (!remoteIPFile.ok) {
		usys_log_debug("[%s] is missing, setting to default: %s",
					   REMOTE_IP_FILE, DEF_REMOTE_IP_FILE);
		config->remoteIPFile = strdup(DEF_REMOTE_IP_FILE);
	} else {
		config->remoteIPFile = strdup(remoteIPFile.u.s);
	}

	if (nodedHost.ok)       free(nodedHost.u.s);
	if (meshConfig.ok)      free(meshConfig.u.s);
	if (remoteIPFile.ok)    free(remoteIPFile.u.s);

	return config->nodedHost && config->meshConfig && config->remoteIPFile;
}

static bool is_valid_hostname_strict(const char *s) {

	size_t i = 0;
	size_t len = 0;
	unsigned char c = 0;

	if (!s || !*s || strlen(s) > 253) {
		return false;
	}

	for (i = 0; s[i]; i++) {
		c = (unsigned char)s[i];
		if (c == '.') {
			if (len == 0 || s[i - 1] == '-') {
				return false;
			}
			len = 0;
			continue;
		}
		if (!isalnum(c) && (c != '-' || len == 0)) {
			return false;
		}
		len++;
		if (len > 63) {
			return false;
		}
	}

	return len > 0 && s[i - 1] != '-';
}

bool read_bootstrap_server_info(char **out) {

	FILE *fp = NULL;
	char line[512] = {0};
	size_t len = 0;

	if (!out) {
		return false;
	}

	*out = NULL;
	fp = fopen(DEF_BOOTSTRAP_FILE, "r");
	if (!fp) {
		usys_log_error("Cannot open %s: %s",
					   DEF_BOOTSTRAP_FILE, strerror(errno));
		return false;
	}

	if (!fgets(line, sizeof(line), fp)) {
		fclose(fp);
		return false;
	}
	fclose(fp);

	len = strcspn(line, "\r\n");
	line[len] = '\0';
	if (!is_valid_hostname_strict(line)) {
		usys_log_error("Invalid hostname in %s", DEF_BOOTSTRAP_FILE);
		return false;
	}

	*out = strdup(line);
	return *out != NULL;
}

int process_config_file(char *fileName, Config *config) {

	FILE *fp = NULL;
	toml_table_t *fileData = NULL;
	toml_table_t *configData = NULL;
	char errBuf[MAX_BUFFER] = {0};

	if (!fileName || !config) return FALSE;

	if ((fp = fopen(fileName, "r")) == NULL) {
		usys_log_error("Error opening config file: %s: %s", fileName,
				  strerror(errno));
		return FALSE;
	}

	/* Parse the TOML file entries. */
	fileData = toml_parse_file(fp, errBuf, sizeof(errBuf));
	fclose(fp);
	if (!fileData) {
		usys_log_error("Cannot parse %s: %s", fileName, errBuf);
		return FALSE;
	}

	/* Parse the config. */
	configData = toml_table_in(fileData, CONFIG);

	if (configData == NULL) {
		usys_log_error("[Config] section parsing error in file: %s", fileName);
		toml_free(fileData);
		return FALSE;
	}

	if (!parse_config(config, configData)) {
		usys_log_error("Unable to parse config file: %s", fileName);
		toml_free(fileData);
		return FALSE;
	}

	if (!read_bootstrap_server_info(&config->bootstrapRemoteServer)) {
		usys_log_debug("Unable to read bootstrap server info");
		config->bootstrapRemoteServer = strdup(DEF_BOOTSTRAP_SERVER);
	}

	toml_free(fileData);
	return config->bootstrapRemoteServer != NULL;
}

void print_config(Config *config) {

	if (config == NULL) return;

	if (config->nodedHost) {
		usys_log_debug("noded host: %s", config->nodedHost);
	}

    usys_log_debug("noded port: %d", config->nodedPort);

	if (config->meshConfig) {
		usys_log_debug("mesh config: %s", config->meshConfig);
	}

	if (config->remoteIPFile) {
		usys_log_debug("remote IP file: %s", config->remoteIPFile);
	}

	if (config->bootstrapRemoteServer) {
		usys_log_debug("bootstrap remote server: %s",
					   config->bootstrapRemoteServer);
	}

	if (config->bootstrapRemotePort) {
		usys_log_debug("bootstrap remote port: %d",
					   config->bootstrapRemotePort);
	}
}

void clear_config(Config *config) {

	if (!config) return;

	free(config->nodedHost);
	free(config->nodeIDFile);
	free(config->orgFile);
	free(config->meshConfig);
	free(config->remoteIPFile);
	free(config->bootstrapRemoteServer);
}
