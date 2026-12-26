/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* One disposable app also serves the local lifecycle gate for Starter. */
#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

static void answer(int fd, const char *version) {
    char line[1024] = {0};
    char path[128] = {0};
    const char *body = "OK";
    const char *status = "200 OK";
    FILE *in = fdopen(fd, "r");
    int length = 0;

    if (!in) {
        close(fd);
        return;
    }

    if (!fgets(line, sizeof(line), in) ||
        sscanf(line, "%*s %127s", path) != 1) {
        fclose(in);
        return;
    }

    while (fgets(line, sizeof(line), in) && strcmp(line, "\r\n")) {
        if (!strncasecmp(line, "Content-Length:", 15)) {
            length = atoi(line + 15);
        }
    }

    while (length > 0 && fgetc(in) != EOF) {
        length--;
    }

    if (!strcmp(path, "/v1/version")) {
        body = version;
    } else if (!strcmp(path, "/v1/ready")) {
        body = "{\"ready\":true}";
    } else if (!strcmp(path, "/v1/gate")) {
        body = "{\"proceed\":true}";
    } else if (strcmp(path, "/v1/ping") && strcmp(path, "/v1/check-in")) {
        status = "404 Not Found";
        body = "unknown path";
    }

    dprintf(fd, "HTTP/1.1 %s\r\nConnection: close\r\n"
                "Content-Length: %zu\r\n\r\n%s", status, strlen(body), body);
    fclose(in);
}

int main(int argc, char **argv) {
    struct sockaddr_in addr = {0};
    char version[32] = {0};
    FILE *file = NULL;
    int reuse = 1;
    int server = -1;
    int client = -1;

    if (argc != 2) {
        return 1;
    }

    /* Read the installed payload independently of the requested tag. */
    file = fopen("VERSION", "r");
    if (!file || !fgets(version, sizeof(version), file)) {
        return 1;
    }
    fclose(file);
    version[strcspn(version, "\r\n")] = '\0';

    signal(SIGPIPE, SIG_IGN);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(atoi(argv[1]));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0 ||
        setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) ||
        bind(server, (struct sockaddr *)&addr, sizeof(addr)) ||
        listen(server, 16)) {
        perror("probe");
        return 1;
    }

    while ((client = accept(server, NULL, NULL)) >= 0) {
        alarm(5);
        answer(client, version);
        alarm(0);
    }

    return 1;
}
