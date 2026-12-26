/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "boot_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define POLL_US 10000
#define POLLS   300

static bool completed(pid_t child) {

    int count = 0;
    int status = 0;
    pid_t result = -1;

    for (count = 0; count < POLLS; count++) {
        result = waitpid(child, &status, WNOHANG);
        if (result == child) {
            if (WIFEXITED(status) && !WEXITSTATUS(status)) {
                return true;
            }
            errno = EIO;
            return false;
        }
        if (result < 0 && errno != EINTR) {
            return false;
        }
        usleep(POLL_US);
    }

    kill(child, SIGKILL);
    for (count = 0; count < 10; count++) {
        if (waitpid(child, NULL, WNOHANG)) {
            break;
        }
        usleep(POLL_US);
    }
    errno = ETIMEDOUT;
    return false;
}

/* The caller supplies an absolute tool path from the board build. */
static void execute(char **args, int input, int output) {

    char *env[] = {NULL};

    if (dup2(input, STDIN_FILENO) < 0 || dup2(output, STDOUT_FILENO) < 0) {
        _exit(126);
    }
    if (fcntl(STDIN_FILENO, F_SETFD, 0) || fcntl(STDOUT_FILENO, F_SETFD, 0)) {
        _exit(126);
    }

    execve(args[0], args, env);
    _exit(127);
}

/* No shell or temporary files on the recovery partition. */
bool run_tool(char **args, const char *input, char *output, size_t size) {

    int in = -1;
    int out = -1;
    int error = 0;
    size_t length = 0;
    ssize_t n = 0;
    pid_t child = -1;
    bool ok = false;

    if (args[0][0] != '/') {
        errno = EINVAL;
        return false;
    }

    in = memfd_create("boot-input", MFD_CLOEXEC);
    if (in < 0) {
        return false;
    }
    out = memfd_create("boot-result", MFD_CLOEXEC);
    if (out < 0) {
        goto end;
    }

    if (input) {
        length = strlen(input);
        if (write(in, input, length) != (ssize_t)length ||
            lseek(in, 0, SEEK_SET)) {
            goto end;
        }
    }

    child = fork();
    if (!child) {
        execute(args, in, out);
    }
    if (child < 0 || !completed(child)) {
        goto end;
    }

    if (output) {
        n = pread(out, output, size, 0);
        if (n < 0 || (size_t)n >= size || memchr(output, 0, n)) {
            errno = EBADMSG;
            goto end;
        }
        output[n] = '\0';
    }
    ok = true;

end:
    error = errno;
    close(in);
    if (out >= 0) {
        close(out);
    }
    errno = error;
    return ok;
}
