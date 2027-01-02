/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef SWITCHD_TFTP_SERVER_H
#define SWITCHD_TFTP_SERVER_H

#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <sys/types.h>

typedef struct {
    pthread_t thread;
    bool running;
    atomic_bool terminate;
    atomic_bool complete;
    int listener;
    int imageFd;
    off_t size;
    struct sockaddr_in local;
    struct in_addr peer;
    char filename[65];
} TftpServer;

/* Zero-initialize once. The caller owns imageFd until stop joins the worker. */
int tftp_server_start(TftpServer *srv, const char *bindIp, int port,
                      const char *peerIp, const char *filename, int imageFd);
bool tftp_server_complete(TftpServer *srv);
void tftp_server_stop(TftpServer *srv);

#endif
