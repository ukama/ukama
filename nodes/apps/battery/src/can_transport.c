/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/can/error.h>
#include <linux/can/raw.h>
#include <net/if_arp.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "can_transport.h"
#include "drv_pylontech.h"

#define TICK_MS       200
#define RETRY_MIN_MS  250
#define RETRY_MAX_MS 4000

/* Match standard data frames only. Subscribe to errors separately. */
#define DATA_FRAME(id) { (id), CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG }

static const struct can_filter filters[] = {
    DATA_FRAME(PYLON_ID_LIMITS),
    DATA_FRAME(PYLON_ID_SOC),
    DATA_FRAME(PYLON_ID_PACK),
    DATA_FRAME(PYLON_ID_ALARMS),
    DATA_FRAME(PYLON_ID_REQUESTS),
    DATA_FRAME(PYLON_ID_VENDOR),
    DATA_FRAME(PYLON_ID_35A),
    DATA_FRAME(PYLON_ID_35F)
};

/* The platform owns interface settings, bitrate and controller restart. */
static int open_bus(const char *name) {

    struct sockaddr_can address = {.can_family = AF_CAN};
    struct ifreq device = {0};
    can_err_mask_t errors = CAN_ERR_MASK;
    int timestamps = 1;
    int fd = -1;
    int result = 0;
#if BATTERY_TEST == 1
    struct pollfd source = {.fd = STDIN_FILENO, .events = POLLIN};

    if (!strcmp(name, "stdin")) {
        /* Do not announce a new connection after the peer closed its pipe. */
        if (poll(&source, 1, 0) > 0 && !(source.revents & POLLIN)) {
            return -EPIPE;
        }
        fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
        return fd < 0 ? -errno : fd;
    }
#endif

    fd = socket(PF_CAN, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, CAN_RAW);
    if (fd < 0) {
        return -errno;
    }

    memcpy(device.ifr_name, name, strlen(name) + 1);
    if (ioctl(fd, SIOCGIFINDEX, &device) < 0) {
        result = -errno;
        goto fail;
    }
    address.can_ifindex = device.ifr_ifindex;

    if (ioctl(fd, SIOCGIFHWADDR, &device) < 0) {
        result = -errno;
        goto fail;
    }
    if (device.ifr_hwaddr.sa_family != ARPHRD_CAN) {
        result = -EPROTOTYPE;
        goto fail;
    }
    if (ioctl(fd, SIOCGIFFLAGS, &device) < 0) {
        result = -errno;
        goto fail;
    }
    if (!(device.ifr_flags & IFF_UP)) {
        result = -ENETDOWN;
        goto fail;
    }

    if (setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS,
                   &timestamps, sizeof(timestamps)) ||
        setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER,
                   filters, sizeof(filters)) ||
        setsockopt(fd, SOL_CAN_RAW, CAN_RAW_ERR_FILTER,
                   &errors, sizeof(errors)) ||
        bind(fd, (struct sockaddr *)&address, sizeof(address))) {
        result = -errno;
        goto fail;
    }

    return fd;

fail:
    close(fd);
    return result;
}

/* Use the kernel arrival time. After a stalled worker, a queued packet
 * must not receive a new lease at dequeue. */
static int read_frame(int fd, struct can_frame *frame, uint64_t *receivedMs) {

    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(struct timespec))];
    } control = {0};
    struct iovec data = {.iov_base = frame, .iov_len = sizeof(*frame)};
    struct msghdr msg = {
        .msg_iov = &data, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes)
    };
    struct cmsghdr *header = NULL;
    struct timespec stamp = {0};
    ssize_t count = recvmsg(fd, &msg, MSG_TRUNC);

    if (count < 0) {
        if (errno == EINTR || errno == EAGAIN) {
            return 0;
        }
        return -errno;
    }
    if (count != sizeof(*frame) || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) {
        return -EMSGSIZE;
    }

    for (header = CMSG_FIRSTHDR(&msg); header;
         header = CMSG_NXTHDR(&msg, header)) {
        if (header->cmsg_level == SOL_SOCKET &&
            header->cmsg_type == SCM_TIMESTAMPNS &&
            header->cmsg_len == CMSG_LEN(sizeof(stamp))) {
            memcpy(&stamp, CMSG_DATA(header), sizeof(stamp));
            break;
        }
    }
    if (stamp.tv_sec <= 0 || stamp.tv_nsec < 0 ||
        stamp.tv_nsec >= 1000000000L) {
        return -ENODATA;
    }

    *receivedMs = (uint64_t)stamp.tv_sec * 1000 + stamp.tv_nsec / 1000000;
    return 1;
}

#if BATTERY_TEST == 1
/* Only the host pipe can split a frame across multiple reads. */
static int read_test_frame(int fd, struct can_frame *frame, size_t *offset) {

    uint8_t *data = (uint8_t *)frame;
    ssize_t count = read(fd, data + *offset, sizeof(*frame) - *offset);

    if (count < 0) {
        if (errno == EINTR || errno == EAGAIN) {
            return 0;
        }
        return -errno;
    }
    if (count == 0) {
        return -EPIPE;
    }

    *offset += (size_t)count;
    if (*offset != sizeof(*frame)) {
        return 0;
    }

    *offset = 0;
    return 1;
}
#endif

/* Stop takes priority. Rebinding the socket alone cannot clear bus-off. */
static int receive_frames(CanTransport *transport, int fd, bool *busOff,
                          int *retryMs) {

    struct pollfd events[] = {
        {.fd = transport->stopFd, .events = POLLIN},
        {.fd = fd, .events = POLLIN}
    };
    struct can_frame frame = {0};
    MetricsStore *store = transport->store;
    uint64_t receivedMs = 0;
#if BATTERY_TEST == 1
    bool testPipe = !strcmp(transport->name, "stdin");
    size_t offset = 0;
#endif
    int ready = 0;
    int result = 0;
    bool error = false;

    for (;;) {
        ready = poll(events, 2, TICK_MS);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -errno;
        }
        if (events[0].revents) {
            return 0;
        }

        metrics_store_tick(store);
        if (!ready) {
            continue;
        }
        if (events[1].revents & (POLLERR | POLLNVAL)) {
            return -ENETDOWN;
        }
        if (!(events[1].revents & POLLIN)) {
            return -EPIPE;
        }

#if BATTERY_TEST == 1
        if (testPipe) {
            result = read_test_frame(fd, &frame, &offset);
        } else
#endif
        {
            result = read_frame(fd, &frame, &receivedMs);
        }
        if (result < 0) {
            return result;
        }
        if (!result) {
            continue;
        }

        error = (frame.can_id & CAN_ERR_FLAG) != 0;
        if (!error || ((frame.can_id & CAN_ERR_RESTARTED) &&
                       !(frame.can_id & CAN_ERR_BUSOFF))) {
            *retryMs = RETRY_MIN_MS;
            if (*busOff) {
                *busOff = false;
                metrics_store_link(store, CAN_ONLINE, 0);
            }
        }
#if BATTERY_TEST == 1
        if (testPipe) {
            metrics_store_frame(store, &frame);
        } else
#endif
        {
            metrics_store_frame_at(store, &frame, receivedMs);
        }
        if (error && (frame.can_id & CAN_ERR_BUSOFF)) {
            *busOff = true;
            return -ENETDOWN;
        }
    }
}

static bool wait_for_retry(CanTransport *transport, int delayMs) {

    struct pollfd stop = {.fd = transport->stopFd, .events = POLLIN};
    int waitMs = 0;
    int ready = 0;

    while (delayMs > 0) {
        waitMs = delayMs < TICK_MS ? delayMs : TICK_MS;
        ready = poll(&stop, 1, waitMs);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready != 0) {
            return false;
        }
        metrics_store_tick(transport->store);
        delayMs -= waitMs;
    }
    return true;
}

static void *can_worker(void *arg) {

    CanTransport *transport = arg;
    MetricsStore *store = transport->store;
    int retryMs = RETRY_MIN_MS;
    int fd = -1;
    int result = 0;
    bool busOff = false;

    for (;;) {
        fd = open_bus(transport->name);
        if (fd < 0) {
            result = fd;
        } else {
            if (!busOff) {
                metrics_store_link(store, CAN_ONLINE, 0);
            }
            result = receive_frames(transport, fd, &busOff, &retryMs);
            close(fd);
            if (!result) {
                break;
            }
        }

        metrics_store_link(store, busOff ? CAN_BUS_OFF : CAN_OFFLINE, -result);
        if (!wait_for_retry(transport, retryMs)) {
            break;
        }
        if (retryMs < RETRY_MAX_MS) {
            retryMs *= 2;
        }
    }
    metrics_store_link(store, CAN_STOPPED, 0);
    return NULL;
}

int can_transport_start(CanTransport *transport, const char *interface,
                        MetricsStore *store) {

    size_t length = interface ? strnlen(interface, IFNAMSIZ) : 0;
    int result = 0;

    if (!transport || !store || !length || length == IFNAMSIZ) {
        return -1;
    }

    memset(transport, 0, sizeof(*transport));
    transport->store = store;
    memcpy(transport->name, interface, length + 1);
    transport->stopFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (transport->stopFd < 0) {
        return -1;
    }

    result = pthread_create(&transport->thread, NULL, can_worker, transport);
    if (result != 0) {
        close(transport->stopFd);
        transport->stopFd = -1;
        return -1;
    }

    transport->running = true;
    return 0;
}

void can_transport_stop(CanTransport *transport) {

    int result = 0;

    if (!transport || !transport->running) {
        return;
    }

    do {
        result = eventfd_write(transport->stopFd, 1);
    } while (result < 0 && errno == EINTR);
    pthread_join(transport->thread, NULL);
    close(transport->stopFd);
    transport->stopFd = -1;
    transport->running = false;
}
