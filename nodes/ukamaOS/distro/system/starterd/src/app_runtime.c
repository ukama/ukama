/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "app_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <time.h>

#include "usys_log.h"
#include "log_router.h"
#include "health.h"

extern char **environ;

#define RUNTIME_LOADER      "lib64/ld-linux-x86-64.so.2"
#define RUNTIME_LIB_PATH    "lib:lib/x86_64-linux-gnu:usr/lib:" \
                            "usr/lib/x86_64-linux-gnu"

typedef struct RuntimeLaunch {
    char  *appRoot;
    char  *loaderPath;
    char  *libraryPath;
    char **argv;
    bool   contained;
} RuntimeLaunch;

static bool runtime_set_workdir(const char *workdir, const char *appRoot) {

    if (workdir && *workdir) {
        return chdir(workdir) == 0;
    }

    if (appRoot && *appRoot) {
        return chdir(appRoot) == 0;
    }

    return true;
}

static int runtime_env_count(char **envp) {

    int n = 0;

    n = 0;
    if (!envp) {
        return 0;
    }

    while (envp[n]) {
        n++;
    }

    return n;
}

static size_t runtime_env_key_len(const char *kv) {

    const char *eq = NULL;

    if (!kv) {
        return 0;
    }

    eq = strchr(kv, '=');
    if (!eq) {
        return strlen(kv);
    }

    return (size_t)(eq - kv);
}

static bool runtime_env_same_key(const char *a, const char *b) {

    size_t alen = 0;
    size_t blen = 0;

    if (!a || !b) {
        return false;
    }

    alen = runtime_env_key_len(a);
    blen = runtime_env_key_len(b);

    if (alen != blen) {
        return false;
    }

    return strncmp(a, b, alen) == 0;
}

static void runtime_free_env_array(char **envp) {

    int i = 0;

    if (!envp) {
        return;
    }

    for (i = 0; envp[i]; i++) {
        free(envp[i]);
    }

    free(envp);
}

static char **runtime_dup_env_array(char **src) {

    int i = 0;
    int n = 0;
    char **dst = NULL;

    n = runtime_env_count(src);

    dst = (char **)calloc(n + 1, sizeof(char *));
    if (!dst) {
        return NULL;
    }

    for (i = 0; i < n; i++) {
        dst[i] = strdup(src[i]);
        if (!dst[i]) {
            runtime_free_env_array(dst);
            return NULL;
        }
    }

    dst[n] = NULL;
    return dst;
}

static char **runtime_env_add(char **envp, const char *kv) {

    int n = 0;
    char **newEnvp = NULL;

    if (!kv) {
        return envp;
    }

    n = runtime_env_count(envp);

    newEnvp = (char **)realloc(envp, sizeof(char *) * (n + 2));
    if (!newEnvp) {
        runtime_free_env_array(envp);
        return NULL;
    }

    newEnvp[n] = strdup(kv);
    if (!newEnvp[n]) {
        runtime_free_env_array(newEnvp);
        return NULL;
    }

    newEnvp[n + 1] = NULL;
    return newEnvp;
}

static bool runtime_env_set(char ***envpRef, const char *kv) {

    int i = 0;
    char **envp = NULL;
    char *dup = NULL;

    if (!envpRef || !kv) {
        return false;
    }

    envp = *envpRef;
    for (i = 0; envp && envp[i]; i++) {
        if (runtime_env_same_key(envp[i], kv)) {
            dup = strdup(kv);
            if (!dup) {
                return false;
            }

            free(envp[i]);
            envp[i] = dup;
            return true;
        }
    }

    envp = runtime_env_add(envp, kv);
    if (!envp) {
        return false;
    }

    *envpRef = envp;
    return true;
}

static bool runtime_env_setf(char ***envpRef,
                             const char *key,
                             const char *value) {

    char *kv = NULL;
    bool ok = false;

    if (!envpRef || !key || !value) {
        return false;
    }

    kv = NULL;
    if (asprintf(&kv, "%s=%s", key, value) < 0) {
        return false;
    }

    ok = runtime_env_set(envpRef, kv);
    free(kv);

    return ok;
}

static char **runtime_build_child_envp(App *app,
                                       RuntimeLaunch *launch,
                                       char **appEnvp) {

    int i = 0;
    char **merged = NULL;

    merged = runtime_dup_env_array(environ);
    if (!merged) {
        return NULL;
    }

    for (i = 0; appEnvp && appEnvp[i]; i++) {
        if (!runtime_env_set(&merged, appEnvp[i])) {
            runtime_free_env_array(merged);
            return NULL;
        }
    }

    if (launch && launch->appRoot) {
        if (!runtime_env_setf(&merged, "UKAMA_APP_ROOT",
                              launch->appRoot)) {
            runtime_free_env_array(merged);
            return NULL;
        }
    }

    if (app && app->name) {
        if (!runtime_env_setf(&merged, "UKAMA_APP_NAME", app->name)) {
            runtime_free_env_array(merged);
            return NULL;
        }
    }

    if (app && app->space) {
        if (!runtime_env_setf(&merged, "UKAMA_APP_SPACE", app->space)) {
            runtime_free_env_array(merged);
            return NULL;
        }
    }

    if (app && app->tag) {
        if (!runtime_env_setf(&merged, "UKAMA_APP_TAG", app->tag)) {
            runtime_free_env_array(merged);
            return NULL;
        }
    }

    if (launch && launch->contained) {
        if (!runtime_env_set(&merged, "UKAMA_RUNTIME=contained")) {
            runtime_free_env_array(merged);
            return NULL;
        }
    }

    return merged;
}

static char *runtime_path_join(const char *a, const char *b) {

    char *p = NULL;

    if (!a || !b) {
        return NULL;
    }

    p = NULL;
    if (asprintf(&p, "%s/%s", a, b) < 0) {
        return NULL;
    }

    return p;
}

static char *runtime_app_root_from_exec(const App *app,
                                        const char *execPath) {

    size_t execLen = 0;
    size_t cmdLen = 0;
    size_t rootLen = 0;
    char *root = NULL;

    if (!app || !app->cmd || !execPath) {
        return NULL;
    }

    if (app->cmd[0] == '/') {
        return NULL;
    }

    execLen = strlen(execPath);
    cmdLen  = strlen(app->cmd);

    if (execLen <= cmdLen) {
        return NULL;
    }

    if (strcmp(execPath + execLen - cmdLen, app->cmd) != 0) {
        return NULL;
    }

    rootLen = execLen - cmdLen;
    while (rootLen > 0 && execPath[rootLen - 1] == '/') {
        rootLen--;
    }

    if (rootLen == 0) {
        return NULL;
    }

    root = (char *)calloc(rootLen + 1, 1);
    if (!root) {
        return NULL;
    }

    memcpy(root, execPath, rootLen);
    root[rootLen] = '\0';

    return root;
}

static char *runtime_make_library_path(const char *appRoot) {

    char *path = NULL;

    if (!appRoot) {
        return NULL;
    }

    path = NULL;
    if (asprintf(&path, "%s/lib:%s/lib/x86_64-linux-gnu:"
                        "%s/usr/lib:%s/usr/lib/x86_64-linux-gnu",
                 appRoot, appRoot, appRoot, appRoot) < 0) {
        return NULL;
    }

    return path;
}

static int runtime_argv_count(char **argv) {

    int n = 0;

    n = 0;
    while (argv && argv[n]) {
        n++;
    }

    return n;
}

static void runtime_free_argv_array(char **argv) {

    int i = 0;

    if (!argv) {
        return;
    }

    for (i = 0; argv[i]; i++) {
        free(argv[i]);
    }

    free(argv);
}

static char **runtime_build_loader_argv(const char *loaderPath,
                                        const char *libraryPath,
                                        const char *execPath,
                                        char **appArgv) {

    int appArgc = 0;
    int i = 0;
    int j = 0;
    int srcStart = 0;
    char **argv = NULL;

    if (!loaderPath || !libraryPath || !execPath) {
        return NULL;
    }

    appArgc  = runtime_argv_count(appArgv);
    srcStart = appArgc > 0 ? 1 : 0;

    argv = (char **)calloc(4 + (appArgc - srcStart) + 1,
                           sizeof(char *));
    if (!argv) {
        return NULL;
    }

    i = 0;
    argv[i++] = strdup(loaderPath);
    argv[i++] = strdup("--library-path");
    argv[i++] = strdup(libraryPath);
    argv[i++] = strdup(execPath);

    for (j = srcStart; j < appArgc; j++) {
        argv[i++] = strdup(appArgv[j]);
    }

    argv[i] = NULL;

    for (j = 0; j < i; j++) {
        if (!argv[j]) {
            runtime_free_argv_array(argv);
            return NULL;
        }
    }

    return argv;
}

static void runtime_launch_init(RuntimeLaunch *launch) {

    if (!launch) {
        return;
    }

    memset(launch, 0, sizeof(RuntimeLaunch));
}

static void runtime_launch_free(RuntimeLaunch *launch) {

    if (!launch) {
        return;
    }

    free(launch->appRoot);
    free(launch->loaderPath);
    free(launch->libraryPath);

    if (launch->contained) {
        runtime_free_argv_array(launch->argv);
    }

    memset(launch, 0, sizeof(RuntimeLaunch));
}

static bool runtime_launch_build(App *app,
                                 const char *execPath,
                                 RuntimeLaunch *launch) {

    char *loaderPath = NULL;
    char *appRoot = NULL;
    char *libraryPath = NULL;
    char **loaderArgv = NULL;

    if (!app || !execPath || !launch) {
        return false;
    }

    runtime_launch_init(launch);

    appRoot = runtime_app_root_from_exec(app, execPath);
    if (!appRoot) {
        launch->argv      = app->argv;
        launch->contained = false;
        return true;
    }

    loaderPath = runtime_path_join(appRoot, RUNTIME_LOADER);
    if (!loaderPath) {
        free(appRoot);
        return false;
    }

    if (access(loaderPath, X_OK) != 0) {
        free(loaderPath);
        launch->appRoot   = appRoot;
        launch->argv      = app->argv;
        launch->contained = false;
        return true;
    }

    libraryPath = runtime_make_library_path(appRoot);
    if (!libraryPath) {
        free(appRoot);
        free(loaderPath);
        return false;
    }

    loaderArgv = runtime_build_loader_argv(loaderPath,
                                           libraryPath,
                                           execPath,
                                           app->argv);
    if (!loaderArgv) {
        free(appRoot);
        free(loaderPath);
        free(libraryPath);
        return false;
    }

    launch->appRoot     = appRoot;
    launch->loaderPath  = loaderPath;
    launch->libraryPath = libraryPath;
    launch->argv        = loaderArgv;
    launch->contained   = true;

    return true;
}

static const char *runtime_exec_path(const char *execPath,
                                     RuntimeLaunch *launch) {

    if (launch && launch->contained && launch->loaderPath) {
        return launch->loaderPath;
    }

    return execPath;
}

static void runtime_child_fail(int fd, int err) {

    if (fd >= 0) {
        (void)write(fd, &err, sizeof(err));
    }

    _exit(127);
}

bool app_runtime_start(Config *config, App *app, const char *execPath) {

    pid_t pid = 0;
    pid_t parent = getpid();
    char **envp = NULL;
    int errPipe[2] = {-1, -1};
    int stdoutPipe[2] = {-1, -1};
    int stderrPipe[2] = {-1, -1};
    int childErr = 0;
    ssize_t n = 0;
    RuntimeLaunch launch = {0};
    char **childEnvp = NULL;
    const char *realExec = NULL;

    if (!config || !app || !execPath) {
        return false;
    }

    envp = app->envp;

    if (pipe2(errPipe, O_CLOEXEC) != 0 ||
        pipe2(stdoutPipe, O_CLOEXEC) != 0 ||
        pipe2(stderrPipe, O_CLOEXEC) != 0) {
        if (errPipe[0] >= 0) close(errPipe[0]);
        if (errPipe[1] >= 0) close(errPipe[1]);
        if (stdoutPipe[0] >= 0) close(stdoutPipe[0]);
        if (stdoutPipe[1] >= 0) close(stdoutPipe[1]);
        if (stderrPipe[0] >= 0) close(stderrPipe[0]);
        if (stderrPipe[1] >= 0) close(stderrPipe[1]);
        usys_log_error("runtime: pipe failed for %s/%s",
                       app->space, app->name);
        return false;
    }

    pid = fork();
    if (pid < 0) {
        close(errPipe[0]);
        close(errPipe[1]);
        close(stdoutPipe[0]);
        close(stdoutPipe[1]);
        close(stderrPipe[0]);
        close(stderrPipe[1]);
        usys_log_error("runtime: fork failed for %s/%s",
                       app->space, app->name);
        return false;
    }

    if (pid == 0) {
        /* A dead supervisor must not leave a trial serving the port. */
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) {
            runtime_child_fail(errPipe[1], ECHILD);
        }

        close(errPipe[0]);
        close(stdoutPipe[0]);
        close(stderrPipe[0]);

        if (dup2(stdoutPipe[1], STDOUT_FILENO) < 0 ||
            dup2(stderrPipe[1], STDERR_FILENO) < 0) {
            runtime_child_fail(errPipe[1], errno);
        }

        close(stdoutPipe[1]);
        close(stderrPipe[1]);

        runtime_launch_init(&launch);

        if (!runtime_launch_build(app, execPath, &launch)) {
            runtime_child_fail(errPipe[1], errno ? errno : EINVAL);
        }

        if (setpgid(0, 0) != 0) {
            runtime_launch_free(&launch);
            runtime_child_fail(errPipe[1], errno);
        }

        if (!runtime_set_workdir(app->workdir, launch.appRoot)) {
            runtime_launch_free(&launch);
            runtime_child_fail(errPipe[1], errno);
        }

        childEnvp = runtime_build_child_envp(app, &launch, envp);
        if (!childEnvp) {
            runtime_launch_free(&launch);
            runtime_child_fail(errPipe[1], ENOMEM);
        }

        realExec = runtime_exec_path(execPath, &launch);
        execve(realExec, launch.argv, childEnvp);

        childErr = errno;
        runtime_free_env_array(childEnvp);
        runtime_launch_free(&launch);
        runtime_child_fail(errPipe[1], childErr);
    }

    close(errPipe[1]);
    close(stdoutPipe[1]);
    close(stderrPipe[1]);

    childErr = 0;
    do {
        n = read(errPipe[0], &childErr, sizeof(childErr));
    } while (n < 0 && errno == EINTR);
    close(errPipe[0]);

    if (n == sizeof(childErr)) {
        close(stdoutPipe[0]);
        close(stderrPipe[0]);
        (void)waitpid(pid, NULL, 0);
        usys_log_error("runtime: exec failed for %s/%s: %s",
                       app->space, app->name, strerror(childErr));
        return false;
    }

    if (n != 0) {
        kill(pid, SIGKILL);
        close(stdoutPipe[0]);
        close(stderrPipe[0]);
        (void)waitpid(pid, NULL, 0);
        usys_log_error("runtime: exec status read failed for %s/%s",
                       app->space, app->name);
        return false;
    }

    app->pid = pid;
    app->pgid = pid;
    app->generation++;

    if (!log_router_register(app->space,
                             app->name,
                             pid,
                             app->generation,
                             stdoutPipe[0],
                             stderrPipe[0])) {
        killpg(pid, SIGKILL);
        (void)waitpid(pid, NULL, 0);
        app->pid = 0;
        app->pgid = 0;
        usys_log_error("runtime: log registration failed for %s/%s",
                       app->space, app->name);
        return false;
    }

    return true;
}

static int runtime_wait_pid(pid_t pid, int timeoutSec, int *statusOut) {

    time_t start = health_now();
    int status = 0;
    pid_t r = 0;

    while (true) {
        r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            if (statusOut) {
                *statusOut = status;
            }
            return 1;
        }

        if (r == -1 && errno == ECHILD) {
            return -1;
        }

        if (!start || health_now() - start >= timeoutSec) {
            break;
        }

        usleep(100 * 1000);
    }

    return 0;
}

bool app_runtime_stop(Config *config, App *app) {

    int status = 0;
    int rc = 0;

    if (!config || !app) {
        return false;
    }

    if (app->pid <= 0 || app->pgid <= 0) {
        return true;
    }

    killpg(app->pgid, SIGTERM);

    status = 0;
    rc = runtime_wait_pid(app->pid, config->termGraceSec, &status);
    if (rc == 1) {
        app_runtime_note_exit(app, status);
        return true;
    }

    if (rc == -1) {
        app->lastPid  = app->pid;
        app->lastPgid = app->pgid;
        app->pid  = 0;
        app->pgid = 0;
        return true;
    }

    killpg(app->pgid, SIGKILL);

    status = 0;
    rc = runtime_wait_pid(app->pid, 2, &status);
    if (rc == 1) {
        app_runtime_note_exit(app, status);
        return true;
    }

    if (rc == -1) {
        app->lastPid  = app->pid;
        app->lastPgid = app->pgid;
        app->pid  = 0;
        app->pgid = 0;
        return true;
    }

    return false;
}

void app_runtime_note_exit(App *app, int status) {

    if (!app) {
        return;
    }

    app->lastPid  = app->pid;
    app->lastPgid = app->pgid;

    if (WIFEXITED(status)) {
        app->lastExitCode   = WEXITSTATUS(status);
        app->lastExitSignal = 0;
    } else if (WIFSIGNALED(status)) {
        app->lastExitCode   = 0;
        app->lastExitSignal = WTERMSIG(status);
    } else {
        app->lastExitCode   = 0;
        app->lastExitSignal = 0;
    }

    app->pid  = 0;
    app->pgid = 0;
}
