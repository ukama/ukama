/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdbool.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>
#include <ulfius.h>
#include <errno.h>
#include <netdb.h>
#include <curl/curl.h>

#include "usys_api.h"
#include "usys_error.h"
#include "usys_log.h"
#include "usys_file.h"
#include "usys_services.h"

#include "nodeInfo.h"
#include "config.h"
#include "mesh_config.h"
#include "server.h"
#include "version.h"

#define DEF_LOG_LEVEL "TRACE"
#define SERVICE_NAME  SERVICE_BOOTSTRAP

/* web_service.c */
extern int start_web_services(struct _u_instance *inst);

static void usage() {

	printf("bootstrap: ukama's node bootstrap client \n");
	printf("Usage: bootstrap [options] \n");
	printf("Options:\n");
	printf("--h, --help                         This help menu. \n");
	printf("--c, --config                       Configuration file \n");
	printf("--o, --once                         Write Mesh files and exit\n");
	printf("--l, --level <ERROR | DEBUG | INFO> Log level for the process. \n");
	printf("--v, --version                      Version. \n");
}

/* Set the verbosity level for logs. */
void set_log_level(char *slevel) {

	int ilevel = LOG_TRACE;

	if (!strcmp(slevel, "DEBUG")) {
		ilevel = USYS_LOG_DEBUG;
	} else if (!strcmp(slevel, "INFO")) {
		ilevel = LOG_INFO;
	} else if (!strcmp(slevel, "ERROR")) {
		ilevel = LOG_ERROR;
	}

	log_set_level(ilevel);
}

static bool write_to_file(const char *fileName, const char *buffer) {

	FILE *fp = NULL;
	size_t bytes = 0;
	size_t count = 0;

	if (!fileName || !buffer || !*buffer) {
		return false;
	}
	fp = fopen(fileName, "w");
	if (!fp) {
		usys_log_error("Error opening %s: %s", fileName, strerror(errno));
		return false;
	}

	bytes = strlen(buffer);
	count = fwrite(buffer, 1, bytes, fp);
	if (fclose(fp)) {
		return false;
	}

	return count == bytes;
}

/* Recovery has the factory identity but does not run node.d. */
static bool read_identity(const char *path, char **nodeID) {

	const char *allowed = "abcdefghijklmnopqrstuvwxyz"
						  "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-";
	char value[130] = {0};
	FILE *fp = NULL;
	size_t len = 0;
	bool ok = false;

	fp = fopen(path, "r");
	if (!fp) {
		return false;
	}

	len = fread(value, 1, sizeof(value), fp);
	ok = feof(fp) && !ferror(fp);
	fclose(fp);
	if (!ok || !len || len == sizeof(value)) {
		return false;
	}

	if (value[len - 1] == '\n') {
		len--;
		value[len] = '\0';
	}
	if (!len || strspn(value, allowed) != len) {
		return false;
	}

	*nodeID = strdup(value);
	return *nodeID != NULL;
}

static bool get_identity(Config *config, char **nodeID) {

	if (config->nodeIDFile) {
		return read_identity(config->nodeIDFile, nodeID);
	}

	config->nodedPort = usys_find_service_port(SERVICE_NODE);
	if (!config->nodedPort) {
		return false;
	}
	return get_nodeID_from_noded(nodeID, config->nodedHost,
								 config->nodedPort) == TRUE;
}

static bool write_mesh_files(Config *config, MeshConfig *mesh,
							 ServerInfo *server, const char *nodeID) {

	char buffer[MAX_BUFFER] = {0};
	int len = 0;

	len = snprintf(buffer, sizeof(buffer), "%s;%s", server->IP, nodeID);
	if (len <= 0 || (size_t)len >= sizeof(buffer)) {
		return false;
	}

	if (mesh->certFile && *mesh->certFile && server->cert) {
		if (!write_to_file(mesh->certFile, server->cert)) {
			return false;
		}
	}
	if (!write_to_file(config->orgFile, server->org)) {
		return false;
	}

	return write_to_file(mesh->remoteIPFile, buffer);
}

int main(int argc, char **argv) {

	Config config = {0};
	MeshConfig mesh = {0};
	ServerInfo server = {0};
	char *configFile = DEF_CONFIG_FILE;
	char *nodeID = NULL;
	int opt = 0;
	int status = EXIT_FAILURE;
	bool once = false;
	struct _u_instance webInst = {0};
	static struct option options[] = {
		{ "config",  required_argument, 0, 'c' },
		{ "level",   required_argument, 0, 'l' },
		{ "help",    no_argument,       0, 'h' },
		{ "version", no_argument,       0, 'v' },
		{ "once",    no_argument,       0, 'o' },
		{ 0,         0,                 0,  0  }
	};

	usys_log_set_service(SERVICE_NAME);
	usys_log_set_level(USYS_LOG_TRACE);

	while ((opt = getopt_long(argc, argv, "c:l:hvo", options, NULL)) != -1) {
		switch (opt) {
		case 'c':
			configFile = optarg;
			break;
		case 'h':
			usage();
			return EXIT_SUCCESS;
		case 'l':
			set_log_level(optarg);
			break;
		case 'v':
			printf("bootstrap - Version: %s\n", VERSION);
			return EXIT_SUCCESS;
		case 'o':
			once = true;
			break;
		default:
			usage();
			return EXIT_FAILURE;
		}
	}

	if (!process_config_file(configFile, &config)) {
		usys_log_error("Error processing config file: %s", configFile);
		goto done;
	}

	if (!read_mesh_config_file(config.meshConfig, &mesh)) {
		usys_log_error("Cannot read Mesh config: %s", config.meshConfig);
		goto done;
	}

	config.bootstrapRemotePort =
		usys_find_service_port(SERVICE_BOOTSTRAP_REMOTE);
	if (!config.bootstrapRemotePort || !get_identity(&config, &nodeID)) {
		usys_log_error("Missing bootstrap port or node identity");
		goto done;
	}
	print_config(&config);

	if (!send_request_to_init_with_exponential_backoff(
			config.bootstrapRemoteServer, config.bootstrapRemotePort,
			nodeID, &server)) {
		usys_log_error("Error sending request to init");
		goto done;
	}

	if (!write_mesh_files(&config, &mesh, &server, nodeID)) {
		usys_log_error("Could not write Mesh configuration");
		goto done;
	}

	if (!once) {
		if (!start_web_services(&webInst)) {
			usys_log_error("Web service failed to start");
			goto done;
		}

		pause();
		ulfius_stop_framework(&webInst);
		ulfius_clean_instance(&webInst);
	}
	status = EXIT_SUCCESS;

done:
	clear_config(&config);
	clear_mesh_config(&mesh);
	free_server_info(&server);
	free(nodeID);
	return status;
}
