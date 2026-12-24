/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "backend.h"
#include "recovery.h"

#if REC_INTERVAL_SEC < 1 || REC_RETRY_SEC < 1 || REC_POLL_SEC < 1
#error Recovery intervals must be positive
#endif

static volatile sig_atomic_t stopping;
static int heartbeat = -1;

static const char *const states[] = {
    "waiting", "unavailable", "rejected", "failed", "trial-armed",
    "trial-pending"
};

static void stop(int signalNumber) {

    (void)signalNumber;
    stopping = 1;
}

static time_t seconds(void) {

    struct timespec now = {0};

    if (clock_gettime(CLOCK_MONOTONIC, &now)) {
        return 0;
    }
    return now.tv_sec;
}

/* healthd observes the worker itself, including hash and transfer progress. */
void health_progress(void) {

    static time_t previous = 0;
    time_t now = seconds();

    if (heartbeat < 0 || (previous && previous == now)) {
        return;
    }
    if (futimens(heartbeat, NULL)) {
        stopping = 1;
        return;
    }
    previous = now;
}

static bool start(int live) {

    struct stat st = {0};
    int flags = O_CREAT | O_WRONLY | O_CLOEXEC | O_EXCL | O_NOFOLLOW;

    if (flock(live, LOCK_EX | LOCK_NB)) {
        return false;
    }
    if (unlinkat(live, "heartbeat", 0) && errno != ENOENT) {
        return false;
    }
    heartbeat = openat(live, "heartbeat", flags, 0600);
    return heartbeat >= 0 && !fstat(heartbeat, &st) &&
           S_ISREG(st.st_mode) && st.st_nlink == 1;
}

static json_t *snapshot(const BootState *boot, const char *phase, uint64_t id) {

    char current[] = {boot->current ? boot->current : '?', 0};
    char next[] = {boot->next ? boot->next : '?', 0};

    return json_pack("{s:s,s:s,s:s,s:s,s:s,s:i,s:s,s:s,s:I,s:I}",
                     "phase", phase, "board", boot->board,
                     "bootId", boot->bootId, "current", current,
                     "next", next, "tries", (int)boot->tries,
                     "release", boot->release, "reason", boot->reason,
                     "repairId", (json_int_t)id,
                     "lastTrialId", (json_int_t)boot->repair);
}

static int status(void) {

    BootState boot = {0};
    json_t *live = read_json(AT_FDCWD, LIVE_DIR "/status.json", 4096);
    json_t *state = NULL;
    char *line = NULL;
    int result = 1;

    if (bootctl_status(&boot)) {
        state = snapshot(&boot, "unavailable", 0);
    } else {
        state = snapshot(&boot, "boot-state", boot.repair);
    }
    if (state && live) {
        json_object_set(state, "agent", live);
    }
    if (state) {
        line = json_dumps(state, JSON_COMPACT);
    }
    if (line && puts(line) >= 0) {
        result = 0;
    }
    free(line);
    json_decref(live);
    json_decref(state);
    return result;
}

static bool restart(void) {

    pid_t pid = fork();
    int code = 0;
    pid_t done = 0;

    if (!pid) {
        execl(REC_REBOOT, REC_REBOOT, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        do {
            done = waitpid(pid, &code, 0);
        } while (done < 0 && errno == EINTR);
    }
    if (pid < 0 || done != pid || !WIFEXITED(code) || WEXITSTATUS(code)) {
        fprintf(stderr, "recovery: reboot failed, trial remains armed\n");
        return false;
    }
    return true;
}

static int work(int live, bool once) {

    BootState boot = {0};
    Result result = WAITING;
    json_t *state = NULL;
    uint64_t id = 0;
    time_t next = 0;
    time_t check = 0;
    bool poll = false;
    bool rebooted = false;

    while (!stopping) {
        health_progress();
        if (seconds() >= next) {
            poll = !once && backend_enabled() && seconds() >= check;
            result = repair_step(&boot, &id, !once, poll);
            if (poll) {
                check = seconds() + REC_POLL_SEC;
            }
            state = snapshot(&boot, states[result], id);
            if (!state || !write_json(live, "status.json", state)) {
                fprintf(stderr, "recovery: cannot publish status\n");
            }
            json_decref(state);
            if (once) {
                fprintf(stderr, "recovery: %s\n", states[result]);
                return result == TRIAL_ARMED ? 0 : 1;
            }

            if (boot.current == 'A') {
                fprintf(stderr, "recovery: run requires B\n");
                return 1;
            }
            next = seconds() + REC_INTERVAL_SEC;
            if ((result == TRIAL_ARMED || result == TRIAL_PENDING) &&
                !rebooted && !stopping) {
                rebooted = restart();
                next = seconds() + REC_RETRY_SEC;
            }
            if (result == REPAIR_FAILED || result == UNAVAILABLE ||
                result == REJECTED) {
                next = seconds() + REC_RETRY_SEC;
            }
        }
        sleep(1);
    }
    return 0;
}

int main(int argc, char **argv) {

    int live = -1;
    int code = 1;
    bool once = false;

    if (argc == 2 && !strcmp(argv[1], "status")) {
        return status();
    }
    if (argc != 2 || (strcmp(argv[1], "run") && strcmp(argv[1], "once"))) {
        fprintf(stderr, "Usage: recovery run | once | status\n");
        return 2;
    }
    once = !strcmp(argv[1], "once");
    umask(0022);
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    signal(SIGPIPE, SIG_IGN);
    if (!private_dir(LIVE_DIR, &live) || !start(live)) {
        perror("recovery: cannot own runtime directory");
        return 1;
    }

    if (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK) {
        code = work(live, once);
        curl_global_cleanup();
    }
    close(heartbeat);
    close(live);
    return code;
}
