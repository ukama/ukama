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

#include "usys_log.h"

#include "mesh_config.h"
#include "toml.h"

/* Plain WebSocket deployments only require the endpoint file. */
int read_mesh_config_file(char *fileName, MeshConfig *meshConfig) {

	int ret=FALSE;
	FILE *fp=NULL;
	toml_table_t *fileData=NULL;
	toml_table_t *clientConfig=NULL;
	toml_datum_t cert = {0};
	toml_datum_t key = {0};
	toml_datum_t remoteIPFile = {0};
	char errBuf[MAX_BUFFER] = {0};

	/* Sanity check. */
	if (fileName == NULL || meshConfig == NULL) return FALSE;

	if ((fp = fopen(fileName, "r")) == NULL) {
		log_error("Error opening config file: %s: %s\n", fileName,
				  strerror(errno));
		return ret;
	}

	/* Parse the TOML file entries. */
	fileData = toml_parse_file(fp, errBuf, sizeof(errBuf));
  	fclose(fp);

	if (!fileData) {
		log_error("Error parsing the config file %s: %s\n", fileName, errBuf);
		return ret;
	}

	/* client-mode entries only */
	clientConfig = toml_table_in(fileData, LOCAL_CONFIG);
	if (clientConfig == NULL) {
		log_error("[%s] section parsing error in file: %s\n", LOCAL_CONFIG,
				  fileName);
		goto done;
	}

	remoteIPFile  = toml_string_in(clientConfig, REMOTE_IP_FILE);
	cert          = toml_string_in(clientConfig, CFG_CERT);
	key           = toml_string_in(clientConfig, CFG_KEY);

	if (!remoteIPFile.ok || !*remoteIPFile.u.s) {
		log_error("[%s] is missing from %s", REMOTE_IP_FILE, fileName);
		goto done;
	}

	meshConfig->remoteIPFile = remoteIPFile.u.s;
	meshConfig->certFile = cert.ok ? cert.u.s : NULL;
	meshConfig->keyFile = key.ok ? key.u.s : NULL;

	ret = TRUE;

 done:
	toml_free(fileData);

	if (!ret) {
		if (remoteIPFile.ok) free(remoteIPFile.u.s);
		if (cert.ok) free(cert.u.s);
		if (key.ok) free(key.u.s);
	}

	return ret;
}

void clear_mesh_config(MeshConfig *config) {

	if (!config) return;

	if (config->remoteIPFile) free(config->remoteIPFile);
	if (config->certFile)     free(config->certFile);
	if (config->keyFile)      free(config->keyFile);
}
