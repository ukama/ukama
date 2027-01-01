/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tftp_server.h"
#include "types.h"
#include "utils.h"

#define TFTP_BLOCK_SIZE 512
#define TFTP_ATTEMPTS   5
#define TFTP_ACK_MS     1000
#define TFTP_POLL_MS    100

static int bind_socket(struct sockaddr_in local) {

    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);

    if (fd >= 0 && bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* A client can request options. Replying with DATA 1 uses the defaults. */
static bool valid_request(const uint8_t *req, size_t len, const char *name) {

    size_t mode = 2 + strlen(name) + 1;
    size_t pos = mode + sizeof("octet");
    const uint8_t *end = NULL;
    bool pair = true;

    if (len < pos || req[0] != 0 || req[1] != 1 ||
        memcmp(req + 2, name, mode - 2) ||
        strncasecmp((const char *)req + mode, "octet", sizeof("octet"))) {
        return false;
    }
    while (pos < len) {
        end = memchr(req + pos, 0, len - pos);
        if (!end || end == req + pos) {
            return false;
        }
        pos = (size_t)(end - req) + 1;
        pair = !pair;
    }
    return pair;
}

/* Only the connected client socket can acknowledge the current block.
 * Repeated ACKs and late packets never extend the retry deadline. */
static bool send_block(TftpServer *srv, int fd, uint8_t *data, size_t len) {

    struct pollfd socketFd = {.fd = fd, .events = POLLIN};
    uint8_t ack[4] = {0};
    int attempt = 0;
    int ready = 0;
    uint64_t deadline = 0;
    ssize_t n = 0;

    for (attempt = 0; attempt < TFTP_ATTEMPTS && !srv->terminate; attempt++) {
        if (send(fd, data, len, 0) != (ssize_t)len) {
            return false;
        }
        deadline = monotonic_msec() + TFTP_ACK_MS;
        while (!srv->terminate && monotonic_msec() < deadline) {
            ready = poll(&socketFd, 1, TFTP_POLL_MS);
            if (!ready || (ready < 0 && errno == EINTR)) {
                continue;
            }
            if (ready < 0 || !(socketFd.revents & POLLIN)) {
                return false;
            }
            n = recv(fd, ack, sizeof(ack), MSG_TRUNC);
            if (n >= 4 && ack[0] == 0 && ack[1] == 5) {
                return false;
            }
            if (n == 4 && ack[0] == 0 && ack[1] == 4 &&
                ack[2] == data[2] && ack[3] == data[3]) {
                return true;
            }
        }
    }
    return false;
}

static bool serve_file(TftpServer *srv, int fd) {

    uint8_t data[4 + TFTP_BLOCK_SIZE] = {0, 3};
    uint16_t block = 1;
    off_t offset = 0;
    size_t count = 0;
    ssize_t n = 0;

    /* A multiple of 512 needs a final zero-length DATA packet. */
    do {
        count = srv->size - offset < TFTP_BLOCK_SIZE ?
                (size_t)(srv->size - offset) : TFTP_BLOCK_SIZE;
        n = pread(srv->imageFd, data + 4, count, offset);
        if (n != (ssize_t)count) {
            return false;
        }
        data[2] = block >> 8;
        data[3] = block & 0xff;
        if (!send_block(srv, fd, data, 4 + count)) {
            return false;
        }
        offset += n;
        block++;
    } while (count == TFTP_BLOCK_SIZE);
    return true;
}

static void *tftp_main(void *arg) {

    TftpServer *srv = arg;
    struct sockaddr_in peer = {0};
    struct sockaddr_in local = srv->local;
    struct pollfd listener = {.fd = srv->listener, .events = POLLIN};
    uint8_t req[512] = {0};
    socklen_t plen = sizeof(peer);
    ssize_t n = 0;
    int ready = 0;
    int fd = -1;

    while (!srv->terminate) {
        ready = poll(&listener, 1, TFTP_POLL_MS);
        if (!ready || (ready < 0 && errno == EINTR)) {
            continue;
        }
        if (ready < 0 || !(listener.revents & POLLIN)) {
            break;
        }
        plen = sizeof(peer);
        n = recvfrom(srv->listener, req, sizeof(req), MSG_TRUNC,
                     (struct sockaddr *)&peer, &plen);
        if (n <= 0 || n > (ssize_t)sizeof(req) ||
            peer.sin_addr.s_addr != srv->peer.s_addr ||
            !valid_request(req, (size_t)n, srv->filename)) {
            continue;
        }

        /* One transfer per job. A duplicate RRQ cannot restart the stream.
         * DATA 1 is retransmitted from the same ephemeral port on timeout. */
        local.sin_port = 0;
        fd = bind_socket(local);
        if (fd >= 0) {
            if (connect(fd, (struct sockaddr *)&peer, plen) == 0) {
                srv->complete = serve_file(srv, fd);
            }
            close(fd);
        }
        break;
    }
    return NULL;
}

static bool unicast_ip(const char *ip, struct in_addr *addr) {

    return ip && inet_pton(AF_INET, ip, addr) == 1 &&
           ntohl(addr->s_addr) >= 0x01000000U &&
           ntohl(addr->s_addr) < 0xe0000000U;
}

int tftp_server_start(TftpServer *srv, const char *bindIp, int port,
                      const char *peerIp, const char *filename, int imageFd) {

    struct stat st = {0};
    size_t len = filename ? strlen(filename) : 0;

    if (!srv || srv->running) {
        return SWITCHD_ERR_INVAL;
    }
    atomic_init(&srv->terminate, false);
    atomic_init(&srv->complete, false);
    if (!unicast_ip(bindIp, &srv->local.sin_addr) ||
        !unicast_ip(peerIp, &srv->peer) || port < 1 || port > UINT16_MAX ||
        !len || len >= sizeof(srv->filename) || strpbrk(filename, "/\\") ||
        !strcmp(filename, ".") || !strcmp(filename, "..") ||
        fstat(imageFd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        return SWITCHD_ERR_INVAL;
    }
    memcpy(srv->filename, filename, len + 1);
    srv->local.sin_family = AF_INET;
    srv->local.sin_port = htons((uint16_t)port);
    srv->imageFd = imageFd;
    srv->size = st.st_size;
    srv->listener = bind_socket(srv->local);
    if (srv->listener < 0) {
        return SWITCHD_ERR_IO;
    }
    if (pthread_create(&srv->thread, NULL, tftp_main, srv) != 0) {
        close(srv->listener);
        return SWITCHD_ERR_INTERNAL;
    }
    srv->running = true;
    return SWITCHD_OK;
}

bool tftp_server_complete(TftpServer *srv) {

    return srv && srv->complete;
}

void tftp_server_stop(TftpServer *srv) {

    if (srv && srv->running) {
        srv->terminate = true;
        pthread_join(srv->thread, NULL);
        close(srv->listener);
        srv->running = false;
    }
}
