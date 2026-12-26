/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "health.h"
#include "installer.h"
#include "usys_log.h"
#include "web_client.h"

#define DIR_FLAGS (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#define READ_FLAGS (O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)
#define MAX_TAG (UPDATE_TAG_SIZE - 1)

static bool valid_name(const char *name) {

    const char *allowed = "abcdefghijklmnopqrstuvwxyz"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-";

    return name && *name && *name != '.' && *name != '-' &&
           strlen(name) <= NAME_MAX && strspn(name, allowed) == strlen(name);
}

bool installer_valid_tag(const char *tag) {

    return valid_name(tag) && strlen(tag) <= MAX_TAG &&
           strcasecmp(tag, "latest") && strcasecmp(tag, "current");
}

static const char *numeric_tag(const char *tag) {

    if (*tag == 'v' && isdigit((unsigned char)tag[1])) {
        return tag + 1;
    }
    return tag;
}

bool installer_tag_matches(const char *tag, const char *version) {

    if (!tag || !version) {
        return false;
    }
    return !strcmp(tag, "latest") ||
           !strcmp(numeric_tag(tag), numeric_tag(version));
}

/* The configured root is trusted. Never follow app or release symlinks. */
static int make_dir(int parent, const char *name) {

    if (mkdirat(parent, name, 0755) == 0) {
        if (parent != AT_FDCWD && fsync(parent)) {
            return -1;
        }
    } else if (errno != EEXIST) {
        return -1;
    }

    return openat(parent, name, DIR_FLAGS);
}

static int open_app(Config *config, App *app) {

    int root = -1;
    int space = -1;
    int dir = -1;

    if (!config || !app || !config->appsRoot || !valid_name(app->space) ||
        !valid_name(app->name)) {
        return -1;
    }

    root = make_dir(AT_FDCWD, config->appsRoot);
    if (root < 0) {
        return -1;
    }
    space = make_dir(root, app->space);
    close(root);
    if (space < 0) {
        return -1;
    }
    dir = make_dir(space, app->name);
    close(space);
    return dir;
}

static bool read_version(int dir, char *version) {

    int fd = openat(dir, "VERSION", READ_FLAGS);
    struct stat file = {0};
    ssize_t n = 0;

    if (fd < 0) {
        return false;
    }
    if (!fstat(fd, &file) && S_ISREG(file.st_mode)) {
        n = read(fd, version, MAX_TAG + 2);
    }
    close(fd);

    if (n <= 0 || n != file.st_size || memchr(version, 0, n)) {
        return false;
    }
    if (version[n - 1] == '\n') {
        n--;
    }
    if (n && version[n - 1] == '\r') {
        n--;
    }
    version[n] = '\0';
    return installer_valid_tag(version);
}

static bool executable(int dir, const char *cmd) {

    char path[PATH_MAX] = {0};
    char *save = NULL;
    char *part = NULL;
    char *next = NULL;
    int parent = -1;
    int child = -1;
    struct stat file = {0};
    bool ok = false;

    if (!cmd || !*cmd || *cmd == '/' || strlen(cmd) >= sizeof(path)) {
        return false;
    }

    strcpy(path, cmd);
    part = strtok_r(path, "/", &save);
    parent = fcntl(dir, F_DUPFD_CLOEXEC, 3);
    if (parent < 0) {
        return false;
    }

    while (part && strcmp(part, "..")) {
        next = strtok_r(NULL, "/", &save);
        if (!next) {
            ok = !fstatat(parent, part, &file, AT_SYMLINK_NOFOLLOW) &&
                 S_ISREG(file.st_mode) && file.st_size > 0 &&
                 (file.st_mode & 0111) && !(file.st_mode & 06000);
            break;
        }
        child = openat(parent, part, DIR_FLAGS);
        close(parent);
        if (child < 0) {
            return false;
        }
        parent = child;
        part = next;
    }

    close(parent);
    return ok;
}

static bool installed(int dir, App *app, const char *tag) {

    char version[MAX_TAG + 3] = {0};
    int release = -1;
    bool ok = false;

    if (!installer_valid_tag(tag)) {
        return false;
    }
    release = openat(dir, tag, DIR_FLAGS);
    if (release < 0) {
        return false;
    }

    ok = read_version(release, version) && !strcmp(version, tag) &&
         executable(release, app->cmd);
    close(release);
    return ok;
}

static bool points_to(int dir, const char *name, const char *target) {

    char link[PATH_MAX] = {0};
    ssize_t n = readlinkat(dir, name, link, sizeof(link));

    return n > 0 && (size_t)n == strlen(target) && !memcmp(link, target, n);
}

bool installer_current(Config *config, App *app) {

    int dir = open_app(config, app);
    bool ok = false;

    if (dir < 0) {
        return false;
    }
    ok = installed(dir, app, app->tag) && points_to(dir, "current", app->tag);
    close(dir);
    return ok;
}

bool installer_switch_current(Config *config, App *app) {

    int dir = open_app(config, app);
    struct stat link = {0};
    bool ok = false;

    if (dir < 0) {
        return false;
    }

    if (!installed(dir, app, app->tag)) {
        goto done;
    }
    if (!points_to(dir, "current", app->tag)) {
        if (!fstatat(dir, "current", &link, AT_SYMLINK_NOFOLLOW)) {
            if (!S_ISLNK(link.st_mode)) {
                goto done;
            }
        } else if (errno != ENOENT) {
            goto done;
        }
        if (unlinkat(dir, ".next", 0) && errno != ENOENT) {
            goto done;
        }
        if (symlinkat(app->tag, dir, ".next") ||
            renameat(dir, ".next", dir, "current")) {
            unlinkat(dir, ".next", 0);
            goto done;
        }
    }
    ok = !fsync(dir) && points_to(dir, "current", app->tag);
    if (ok) {
        app->installState = INSTALL_STATE_SWITCHED;
    }

done:
    close(dir);
    return ok;
}

bool installer_revert_to_last_good(Config *config, App *app) {

    char *old = NULL;

    if (!app || !app->lastGoodTag) {
        return false;
    }
    old = app->tag;
    app->tag = strdup(app->lastGoodTag);
    if (!app->tag || !installer_switch_current(config, app)) {
        free(app->tag);
        app->tag = old;
        return false;
    }

    free(old);
    return true;
}

/* WIMC aliases may point to a canonical archive in the same cache. */
static int cache_open(int dir, const char *name, const char *tag) {

    char file[NAME_MAX + 1] = {0};
    char target[NAME_MAX + 1] = {0};
    const char *suffix = ".tar.gz";
    const char *version = NULL;
    ssize_t size = 0;
    size_t prefix = strlen(name);
    int fd = -1;
    int n = 0;

    n = snprintf(file, sizeof(file), "%s_%s%s", name, tag, suffix);
    if (n < 1 || (size_t)n >= sizeof(file)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    fd = openat(dir, file, READ_FLAGS);
    if (fd >= 0 || errno != ELOOP) {
        return fd;
    }

    size = readlinkat(dir, file, target, sizeof(target));
    if (size <= 0 || (size_t)size >= sizeof(target) ||
        (size_t)size <= prefix + 1 + strlen(suffix) ||
        strncmp(target, name, prefix) || target[prefix] != '_' ||
        strcmp(target + size - strlen(suffix), suffix)) {
        errno = EINVAL;
        return -1;
    }

    target[size - strlen(suffix)] = '\0';
    version = target + prefix + 1;
    if (!installer_valid_tag(version) || !installer_tag_matches(tag, version)) {
        errno = EINVAL;
        return -1;
    }
    target[size - strlen(suffix)] = '.';
    return openat(dir, target, READ_FLAGS);
}

static int cached(Config *config, App *app, const char *tag) {

    int dir = open(config->pkgsDir, DIR_FLAGS);
    int fd = -1;
    int error = 0;
    char alternate[MAX_TAG + 2] = {0};

    if (dir < 0) {
        return -1;
    }

    fd = cache_open(dir, app->name, tag);
    if (fd < 0 && errno == ENOENT &&
        isdigit((unsigned char)*numeric_tag(tag))) {
        if (*tag == 'v') {
            fd = cache_open(dir, app->name, tag + 1);
        } else {
            snprintf(alternate, sizeof(alternate), "v%s", tag);
            fd = cache_open(dir, app->name, alternate);
        }
    }
    error = errno;
    close(dir);
    errno = error;
    return fd;
}

static int package(Config *config, App *app, const char *tag,
                   const char *hub, bool *pending) {

    char *path = NULL;
    char *actual = NULL;
    int fd = cached(config, app, tag);

    if (fd >= 0 || errno != ENOENT) {
        return fd;
    }

    if (!wc_fetch_package(config, app->name, tag, hub, &path, &actual)) {
        *pending = true;
    } else if (!actual || !*actual) {
        fd = cached(config, app, tag);
    } else if (installer_valid_tag(actual) &&
               installer_tag_matches(tag, actual)) {
        /* Never open a backend-supplied pathname. */
        fd = cached(config, app, actual);
    }
    free(path);
    free(actual);
    return fd;
}

static bool same_file(int a, int b, const char *name) {

    char left[8192] = {0};
    char right[8192] = {0};
    int x = openat(a, name, READ_FLAGS);
    int y = openat(b, name, READ_FLAGS);
    ssize_t n = 0;
    bool ok = false;

    if (x >= 0 && y >= 0) {
        while ((n = read(x, left, sizeof(left))) > 0) {
            if (read(y, right, n) != n || memcmp(left, right, n)) {
                break;
            }
            health_progress();
        }
        ok = n == 0 && read(y, right, 1) == 0;
    }
    if (x >= 0) {
        close(x);
    }
    if (y >= 0) {
        close(y);
    }
    return ok;
}

static bool same_tree(int a, int b, const char *x, const char *y);

static bool same_member(int a, int b, const char *name) {

    struct stat left = {0};
    struct stat right = {0};
    char *target = NULL;
    ssize_t n = 0;
    bool ok = false;

    if (fstatat(a, name, &left, AT_SYMLINK_NOFOLLOW) ||
        fstatat(b, name, &right, AT_SYMLINK_NOFOLLOW) ||
        left.st_mode != right.st_mode) {
        return false;
    }

    if (S_ISDIR(left.st_mode)) {
        return same_tree(a, b, name, name);
    }
    if (S_ISLNK(left.st_mode)) {
        target = calloc(1, PATH_MAX);
        if (!target) {
            return false;
        }
        n = readlinkat(a, name, target, PATH_MAX);
        ok = n > 0 && n < PATH_MAX && points_to(b, name, target);
        free(target);
        return ok;
    }

    return S_ISREG(left.st_mode) && left.st_size == right.st_size &&
           same_file(a, b, name);
}

static DIR *subdir(int parent, const char *name) {

    int fd = openat(parent, name, DIR_FLAGS);
    DIR *dir = NULL;

    if (fd >= 0) {
        dir = fdopendir(fd);
        if (!dir) {
            close(fd);
        }
    }
    return dir;
}

static bool dot(const char *name) {

    return !strcmp(name, ".") || !strcmp(name, "..");
}

/* A matching directory name is not evidence of a complete installation. */
static bool same_tree(int a, int b, const char *x, const char *y) {

    DIR *left = subdir(a, x);
    DIR *right = subdir(b, y);
    struct dirent *entry = NULL;
    unsigned count = 0;
    bool ok = false;

    if (!left || !right) {
        goto done;
    }
    errno = 0;
    while ((entry = readdir(left))) {
        if (dot(entry->d_name)) {
            continue;
        }
        if (!same_member(dirfd(left), dirfd(right), entry->d_name)) {
            goto done;
        }
        count++;
        errno = 0;
    }
    if (errno) {
        goto done;
    }

    while ((entry = readdir(right))) {
        if (!dot(entry->d_name)) {
            if (!count) {
                goto done;
            }
            count--;
        }
    }
    ok = !errno && !count;

done:
    if (left) {
        closedir(left);
    }
    if (right) {
        closedir(right);
    }
    return ok;
}

/* Clean only Starter's private staging directory, including interrupted work.
 * Version names cannot start with a dot.
 */
static bool discard(int parent, const char *name, unsigned depth) {

    DIR *dir = NULL;
    struct dirent *entry = NULL;
    bool ok = false;

    if (!depth) {
        return false;
    }
    dir = subdir(parent, name);
    if (!dir) {
        return errno == ENOENT;
    }

    errno = 0;
    while ((entry = readdir(dir))) {
        if (dot(entry->d_name)) {
            continue;
        }
        if (unlinkat(dirfd(dir), entry->d_name, 0) &&
            !discard(dirfd(dir), entry->d_name, depth - 1)) {
            goto done;
        }
        errno = 0;
    }
    ok = !errno && !unlinkat(parent, name, AT_REMOVEDIR);

done:
    closedir(dir);
    return ok;
}

/* Accept a flat tree or the builder's single name_VERSION wrapper. */
static int payload(int stage, char *name) {

    DIR *dir = NULL;
    struct dirent *entry = NULL;
    struct stat file = {0};
    unsigned count = 0;

    if (!fstatat(stage, "VERSION", &file, AT_SYMLINK_NOFOLLOW)) {
        return openat(stage, ".", DIR_FLAGS);
    }

    dir = subdir(stage, ".");
    if (!dir) {
        return -1;
    }
    errno = 0;
    while ((entry = readdir(dir))) {
        if (dot(entry->d_name)) {
            continue;
        }
        if (++count > 1 || !valid_name(entry->d_name)) {
            closedir(dir);
            return -1;
        }
        strcpy(name, entry->d_name);
    }
    if (errno || count != 1) {
        closedir(dir);
        return -1;
    }

    closedir(dir);
    return openat(stage, name, DIR_FLAGS);
}

static bool publish(int dir, int stage, App *app, const char *tag,
                    char **version) {

    char name[NAME_MAX + 1] = {0};
    char expected[NAME_MAX + 1] = {0};
    char actual[MAX_TAG + 3] = {0};
    int source = payload(stage, name);
    int parent = *name ? stage : dir;
    const char *path = *name ? name : ".stage";
    bool ok = false;
    int n = 0;

    if (source < 0) {
        return false;
    }
    if (!read_version(source, actual) || !installer_tag_matches(tag, actual) ||
        !executable(source, app->cmd)) {
        goto done;
    }
    if (*name) {
        n = snprintf(expected, sizeof(expected), "%s_%s", app->name, actual);
        if (n <= 0 || (size_t)n >= sizeof(expected) || strcmp(name, expected)) {
            goto done;
        }
    }

    if (fchmod(source, 0755) || fsync(source)) {
        goto done;
    }
    if (syscall(SYS_renameat2, parent, path, dir, actual, RENAME_NOREPLACE)) {
        if (errno != EEXIST || !same_tree(source, dir, ".", actual)) {
            goto done;
        }
    }

    if (fsync(parent) || fsync(dir) || !installed(dir, app, actual)) {
        goto done;
    }

    *version = strdup(actual);
    ok = *version != NULL;

done:
    close(source);
    return ok;
}

static bool prepare(Config *config, App *app, const char *tag, const char *hub,
                    const char *sha256, char **version, bool *pending) {

    int dir = open_app(config, app);
    int stage = -1;
    int source = -1;
    bool ok = false;

    if (dir < 0) {
        return false;
    }

    source = package(config, app, tag, hub, pending);
    if (source < 0 || !discard(dir, ".stage", 34) ||
        mkdirat(dir, ".stage", 0700)) {
        goto done;
    }

    stage = openat(dir, ".stage", DIR_FLAGS);
    if (stage >= 0 && app_unpack_package(source, stage, sha256)) {
        ok = publish(dir, stage, app, tag, version);
    }
    if (!discard(dir, ".stage", 34)) {
        usys_log_warn("install: unable to clean stage for %s", app->name);
    }

done:
    if (source >= 0) {
        close(source);
    }
    if (stage >= 0) {
        close(stage);
    }
    close(dir);
    return ok;
}

bool installer_stage(Config *config, App *app, const char *tag,
                     const char *hub, const char *sha256, char **version) {

    bool pending = false;

    if (!version) {
        return false;
    }
    *version = NULL;
    if (!installer_valid_tag(tag)) {
        return false;
    }

    return prepare(config, app, tag, hub, sha256, version, &pending);
}

bool installer_ensure_installed(Config *config, App *app, const char *hub) {

    int dir = open_app(config, app);
    char *version = NULL;
    bool pending = false;
    bool ready = false;

    if (dir < 0) {
        return false;
    }
    ready = installed(dir, app, app->tag);
    close(dir);

    if (ready) {
        app->installState = INSTALL_STATE_SWITCHED;
        return true;
    }

    if (!installer_valid_tag(app->tag) &&
        (!app->tag || strcmp(app->tag, "latest"))) {
        return false;
    }

    if (!prepare(config, app, app->tag, hub, NULL, &version, &pending)) {
        app->installState = INSTALL_STATE_FAILED;
        if (pending) {
            app->installState = INSTALL_STATE_PENDING;
            app->state = APP_STATE_STOPPED;
            app->reason = APP_REASON_PACKAGE_MISSING;
        }
        return false;
    }

    free(app->tag);
    app->tag = version;
    app->installState = INSTALL_STATE_SWITCHED;
    return true;
}
