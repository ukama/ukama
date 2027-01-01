/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Synthetic PYLON low-voltage V1.2 peer. Keep the encoder independent
 * of the decoder. All values below are fixtures, never charger settings. */

#include <errno.h>
#include <limits.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const char *interface;
    const char *scenario;
    unsigned count;
    unsigned intervalMs;
    bool stream;
    bool heartbeat;
} Options;

static const char *const scenarios[] = {
    "normal", "charging", "discharging", "full", "low", "zero", "force",
    "inhibit", "fault", "missing-limits", "malformed", "unsupported",
    "recovery", "duplicate", NULL
};

static void usage(const char *name) {

    int i = 0;

    fprintf(stderr, "Usage: %s [--interface vcan0 | --stdout] [--count N]\n"
            "       [--interval-ms N] [--require-heartbeat] [--scenario NAME]\n"
            "Default: continuous, 1000 ms, normal. "
            "--stdout emits binary CAN frames.\n"
            "Scenarios:", name);
    for (i = 0; scenarios[i]; i++) {
        fprintf(stderr, " %s", scenarios[i]);
    }
    fprintf(stderr, "\n");
}

static bool parse_number(const char *text, unsigned *value) {

    unsigned long number = 0;

    if (!*text || strspn(text, "0123456789") != strlen(text)) {
        return false;
    }

    errno = 0;
    number = strtoul(text, NULL, 10);
    if (errno || number == 0 || number > INT_MAX) {
        return false;
    }
    *value = (unsigned)number;
    return true;
}

static bool parse_options(Options *options, int argc, char **argv) {

    int i = 0;
    const char *arg = NULL;

    for (i = 1; i < argc; i++) {
        arg = argv[i];
        if (!strcmp(arg, "--stdout")) {
            options->stream = true;
        } else if (!strcmp(arg, "--require-heartbeat")) {
            options->heartbeat = true;
        } else if (i + 1 >= argc) {
            return false;
        } else if (!strcmp(arg, "--interface")) {
            options->interface = argv[++i];
        } else if (!strcmp(arg, "--scenario")) {
            options->scenario = argv[++i];
        } else if (!strcmp(arg, "--count")) {
            if (!parse_number(argv[++i], &options->count)) {
                return false;
            }
        } else if (!strcmp(arg, "--interval-ms")) {
            if (!parse_number(argv[++i], &options->intervalMs)) {
                return false;
            }
        } else {
            return false;
        }
    }

    if (options->stream && (options->interface || options->heartbeat)) {
        return false;
    }
    if (!options->interface) {
        options->interface = "vcan0";
    }

    for (i = 0; scenarios[i]; i++) {
        if (!strcmp(options->scenario, scenarios[i])) {
            return true;
        }
    }
    return false;
}

static bool is_vcan(struct nlmsghdr *header, ssize_t bytes, int index) {

    struct ifinfomsg *link = NULL;
    struct rtattr *attr = NULL;
    struct rtattr *info = NULL;
    int size = 0;
    int nested = 0;

    if (!NLMSG_OK(header, bytes) || header->nlmsg_type != RTM_NEWLINK ||
        header->nlmsg_len < NLMSG_LENGTH(sizeof(*link))) {
        return false;
    }

    link = NLMSG_DATA(header);
    if (link->ifi_index != index || !(link->ifi_flags & IFF_UP)) {
        return false;
    }

    size = IFLA_PAYLOAD(header);
    for (attr = IFLA_RTA(link); RTA_OK(attr, size);
         attr = RTA_NEXT(attr, size)) {
        if ((attr->rta_type & NLA_TYPE_MASK) != IFLA_LINKINFO) {
            continue;
        }

        nested = RTA_PAYLOAD(attr);
        info = RTA_DATA(attr);
        while (RTA_OK(info, nested)) {
            if (info->rta_type == IFLA_INFO_KIND) {
                return RTA_PAYLOAD(info) == sizeof("vcan") &&
                       !memcmp(RTA_DATA(info), "vcan", sizeof("vcan"));
            }
            info = RTA_NEXT(info, nested);
        }
    }
    return false;
}

/* Interface names are arbitrary. Verify the bound device's kernel type. */
static bool verify_link(int index) {

    struct {
        struct nlmsghdr header;
        struct ifinfomsg link;
    } query = {
        .header = {.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg)),
                   .nlmsg_type = RTM_GETLINK, .nlmsg_flags = NLM_F_REQUEST},
        .link = {.ifi_index = index}
    };
    union {
        struct nlmsghdr header;
        uint8_t bytes[8192];
    } reply = {0};
    struct sockaddr_nl kernel = {.nl_family = AF_NETLINK};
    struct sockaddr_nl sender = {0};
    socklen_t size = sizeof(sender);
    struct timeval timeout = {.tv_sec = 1};
    ssize_t bytes = 0;
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);

    if (fd < 0) {
        return false;
    }

    if (!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) &&
        sendto(fd, &query, sizeof(query), 0, (struct sockaddr *)&kernel,
               sizeof(kernel)) == sizeof(query)) {
        bytes = recvfrom(fd, reply.bytes, sizeof(reply.bytes), 0,
                         (struct sockaddr *)&sender, &size);
    }
    close(fd);
    return bytes > 0 && size == sizeof(sender) &&
           sender.nl_family == AF_NETLINK && sender.nl_pid == 0 &&
           is_vcan(&reply.header, bytes, index);
}

static int open_peer(const Options *options) {

    struct sockaddr_can address = {.can_family = AF_CAN};
    struct can_filter filter = {
        .can_id = 0x305,
        .can_mask = CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG
    };
    socklen_t size = options->heartbeat ? sizeof(filter) : 0;
    struct stat output = {0};
    int fd = -1;

    if (options->stream) {
        if (fstat(STDOUT_FILENO, &output) ||
            (!S_ISFIFO(output.st_mode) && !S_ISREG(output.st_mode))) {
            fprintf(stderr, "Redirect --stdout to a pipe or regular file\n");
            return -1;
        }
        return STDOUT_FILENO;
    }

    address.can_ifindex = if_nametoindex(options->interface);
    fd = socket(PF_CAN, SOCK_RAW | SOCK_CLOEXEC, CAN_RAW);
    if (address.can_ifindex <= 0 || fd < 0 ||
        setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, &filter, size) ||
        bind(fd, (struct sockaddr *)&address, sizeof(address)) ||
        !verify_link(address.can_ifindex)) {
        fprintf(stderr, "Cannot verify an active vcan device: %s\n",
                options->interface);
        if (fd >= 0) {
            close(fd);
        }
        return -1;
    }
    return fd;
}

/* A simulated handshake. Only the host may send 0x305. */
static bool seen_heartbeat(int fd) {

    struct can_frame frame = {0};
    const uint8_t zeros[8] = {0};
    bool seen = false;
    int i = 0;

    for (i = 0; i < 64; i++) {
        if (recv(fd, &frame, sizeof(frame), MSG_DONTWAIT) != sizeof(frame)) {
            break;
        }
        if (frame.can_id == 0x305 && frame.can_dlc == 8 &&
            !memcmp(frame.data, zeros, sizeof(zeros))) {
            seen = true;
        }
    }
    return seen;
}

static void put_word(uint8_t *out, int value) {

    out[0] = (uint8_t)value;
    out[1] = (uint8_t)((uint16_t)value >> 8);
}

static bool emit_cycle(int fd, const char *scenario, uint64_t cycle) {

    enum { LIMITS, SOC, PACK, ALARMS, REQUESTS, VENDOR, FRAME_COUNT };
    struct can_frame frames[FRAME_COUNT] = {
        [LIMITS]   = {.can_id = 0x351, .can_dlc = 8},
        [SOC]      = {.can_id = 0x355, .can_dlc = 4},
        [PACK]     = {.can_id = 0x356, .can_dlc = 6},
        [ALARMS]   = {.can_id = 0x359, .can_dlc = 7,
                      .data = {0, 0, 0, 0, 1, 'P', 'N'}},
        [REQUESTS] = {.can_id = 0x35C, .can_dlc = 2, .data = {0xC0}},
        [VENDOR]   = {.can_id = 0x35E, .can_dlc = 8, .data = "PYLON   "}
    };
    int soc = 75;
    int current = 20;
    int temperature = 250;
    int charge = 200;
    int discharge = 250;
    int i = 0;
    int copies = 0;

    if (!strcmp(scenario, "charging")) {
        soc = cycle >= 25 ? 100 : 75 + (int)cycle;
        current = 100;
    } else if (!strcmp(scenario, "discharging")) {
        soc = cycle >= 75 ? 0 : 75 - (int)cycle;
        current = -20;
    } else if (!strcmp(scenario, "full")) {
        soc = 100;
    } else if (!strcmp(scenario, "low")) {
        soc = 10;
        current = -20;
        frames[ALARMS].data[2] = 0x04;
    } else if (!strcmp(scenario, "force")) {
        soc = 15;
        discharge = 0;
        frames[REQUESTS].data[0] = 0xA0;
    } else if (!strcmp(scenario, "zero") || !strcmp(scenario, "fault")) {
        current = charge = discharge = 0;
        if (!strcmp(scenario, "fault")) {
            temperature = 650;
            frames[ALARMS].data[0] = 0x08;
            frames[ALARMS].data[2] = 0x08;
            frames[REQUESTS].data[0] = 0;
        }
    } else if (!strcmp(scenario, "inhibit")) {
        current = 0;
        frames[REQUESTS].data[0] = 0;
    } else if (!strcmp(scenario, "malformed")) {
        frames[LIMITS].can_dlc = 3;
    } else if (!strcmp(scenario, "unsupported")) {
        frames[SOC].can_dlc = 6;
        frames[ALARMS] = (struct can_frame){.can_id = 0x35A, .can_dlc = 8};
        frames[REQUESTS] = (struct can_frame){.can_id = 0x35F, .can_dlc = 8};
    } else if (!strcmp(scenario, "recovery") && cycle >= 3 && cycle < 9) {
        return true;
    }

    if (soc == 100) {
        charge = current = 0;
        frames[REQUESTS].data[0] = 0x40;
    } else if (soc == 0) {
        discharge = current = 0;
        frames[REQUESTS].data[0] = 0x80;
    }

    /* 0.1 V, 0.1 A limits, whole percentages, 0.01 V, 0.1 A, 0.1 C. */
    put_word(frames[LIMITS].data, 532);
    put_word(frames[LIMITS].data + 2, charge);
    put_word(frames[LIMITS].data + 4, discharge);
    put_word(frames[SOC].data, soc);
    put_word(frames[SOC].data + 2, 98);
    put_word(frames[PACK].data, 5020);
    put_word(frames[PACK].data + 2, current);
    put_word(frames[PACK].data + 4, temperature);

    for (i = 0; i < FRAME_COUNT; i++) {
        if (i == LIMITS && cycle && !strcmp(scenario, "missing-limits")) {
            continue;
        }

        copies = i == LIMITS && !strcmp(scenario, "duplicate") ? 2 : 1;
        while (copies-- > 0) {
            if (write(fd, &frames[i], CAN_MTU) != CAN_MTU) {
                perror("CAN peer write");
                return false;
            }
        }
    }
    return true;
}

int main(int argc, char **argv) {

    Options options = {.scenario = "normal", .intervalMs = 1000};
    struct timespec interval = {0};
    uint64_t cycle = 0;
    int fd = -1;

    if (argc == 2 && !strcmp(argv[1], "--help")) {
        usage(argv[0]);
        return 0;
    }
    if (!parse_options(&options, argc, argv)) {
        usage(argv[0]);
        return 2;
    }
    fd = open_peer(&options);
    if (fd < 0) {
        return 1;
    }

    interval.tv_sec = options.intervalMs / 1000;
    interval.tv_nsec = (options.intervalMs % 1000) * 1000000L;
    while (!options.count || cycle < options.count) {
        if ((!options.heartbeat || !cycle || seen_heartbeat(fd)) &&
            !emit_cycle(fd, options.scenario, cycle)) {
            return 1;
        }

        cycle++;
        if (cycle != options.count && nanosleep(&interval, NULL)) {
            perror("interval");
            return 1;
        }
    }
    return close(fd) ? 1 : 0;
}
