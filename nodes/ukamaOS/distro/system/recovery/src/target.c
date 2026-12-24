/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "recovery.h"

/* Use kernel device numbers. A path or a filesystem label alone can lie. */
static bool disk_of(dev_t device, int partition, char *disk) {

    char path[PATH_MAX] = {0};
    char *leaf = NULL;
    FILE *file = NULL;
    int number = 0;
    int size = 0;

    size = snprintf(path, sizeof(path), REC_SYS_DIR "/dev/block/%u:%u",
                    major(device), minor(device));
    if (size <= 0 || (size_t)size >= sizeof(path) ||
        !realpath(path, disk)) {
        return false;
    }

    size = snprintf(path, sizeof(path), "%s/partition", disk);
    if (size <= 0 || (size_t)size >= sizeof(path)) {
        return false;
    }
    file = fopen(path, "re");
    if (!file) {
        return false;
    }
    if (fscanf(file, "%d", &number) != 1) {
        number = 0;
    }
    fclose(file);
    leaf = strrchr(disk, '/');
    if (number != partition || !leaf || leaf == disk) {
        return false;
    }
    *leaf = '\0';
    return true;
}

static bool production(dev_t device) {

    char primary[PATH_MAX] = {0};
    char storage[PATH_MAX] = {0};
    struct stat root = {0};
    struct stat data = {0};

    if (stat(REC_ROOT_DIR, &root) || lstat(REC_DATA_DIR, &data) ||
        device == data.st_dev || device == root.st_dev) {
        return false;
    }

    return disk_of(device, 2, primary) && disk_of(data.st_dev, 3, storage) &&
           !strcmp(primary, storage);
}

/* O_EXCL also rejects a filesystem in use in a different mount namespace. */
static int primary_device(int flags, dev_t *device) {

    struct stat st = {0};
    int fd = -1;

    fd = open(REC_A_DEVICE, flags | O_EXCL | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st) || !S_ISBLK(st.st_mode) || !production(st.st_rdev)) {
        close(fd);
        errno = ENODEV;
        return -1;
    }
    *device = st.st_rdev;
    return fd;
}

/* GRUB locates A by its filesystem UUID, even after a full repair. */
static bool valid_image(int source, const Repair *job) {

    unsigned char magic[2] = {0};
    unsigned char uuid[16] = {0};
    char value[37] = {0};
    size_t i = 0;
    size_t pos = 0;

    if (pread(source, magic, sizeof(magic), 1024 + 56) != sizeof(magic) ||
        magic[0] != 0x53 || magic[1] != 0xef) {
        return false;
    }
    if (!*REC_A_UUID) {
        return strcmp(job->board, "com") != 0;
    }
    /* The ext4 superblock starts at byte 1024. s_uuid is at offset 104. */
    if (pread(source, uuid, sizeof(uuid), 1024 + 104) != sizeof(uuid)) {
        return false;
    }
    for (i = 0; i < sizeof(uuid); i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            value[pos++] = '-';
        }
        snprintf(value + pos, 3, "%02x", uuid[i]);
        pos += 2;
    }
    return !strcasecmp(value, REC_A_UUID);
}

static bool copy_image(int source, int device, uint64_t left) {

    char block[65536] = {0};
    size_t size = 0;

    while (left) {
        size = left < sizeof(block) ? (size_t)left : sizeof(block);
        if (!read_bytes(source, block, size) ||
            !write_all(device, block, size)) {
            return false;
        }
        left -= size;
        health_progress();
    }
    return true;
}

bool target_write(int source, const Repair *job) {

    int fd = -1;
    dev_t device = 0;
    uint64_t bytes = 0;
    int readonly = 1;
    bool ok = false;

    if (!valid_image(source, job) || lseek(source, 0, SEEK_SET)) {
        return false;
    }
    fd = primary_device(O_RDWR, &device);
    if (fd < 0) {
        return false;
    }

    /* The signed artifact is a partition image, never a whole disk. */
    if (!ioctl(fd, BLKROGET, &readonly) && !readonly &&
        !ioctl(fd, BLKGETSIZE64, &bytes) && bytes == job->size &&
        copy_image(source, fd, bytes) && !fsync(fd) &&
        !ioctl(fd, BLKFLSBUF) && !lseek(fd, 0, SEEK_SET)) {
        ok = verify_digest(fd, job);
    }
    return !close(fd) && ok;
}

static bool private_mounts(void) {

    static bool ready = false;

    if (!ready) {
        if (unshare(CLONE_NEWNS) ||
            mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) {
            return false;
        }
        ready = true;
    }
    return true;
}

/* Pin the checked device path while releasing the exclusive claim.
 * Mount must acquire its own exclusive claim on the same block device.
 */
static bool mount_primary(dev_t *device, unsigned long flags,
                          const char *options) {

    char path[PATH_MAX] = {0};
    int fd = primary_device(O_RDONLY, device);
    int pin = -1;
    int n = 0;
    bool ok = false;

    if (fd < 0) {
        return false;
    }
    n = snprintf(path, sizeof(path), REC_LIVE_PROC "/self/fd/%d", fd);
    if (n > 0 && (size_t)n < sizeof(path)) {
        pin = open(path, O_PATH | O_CLOEXEC);
    }
    if (close(fd) || pin < 0) {
        if (pin >= 0) {
            close(pin);
        }
        return false;
    }
    n = snprintf(path, sizeof(path), REC_LIVE_PROC "/self/fd/%d", pin);
    ok = n > 0 && (size_t)n < sizeof(path) &&
         !mount(path, MOUNT_DIR, "ext4", flags, options);
    close(pin);
    return ok;
}

int target_mount(bool writable) {

    unsigned long flags = MS_NOSUID | MS_NODEV | MS_NOEXEC;
    const char *options = NULL;
    struct stat st = {0};
    dev_t device = 0;
    int fd = -1;

    if (!private_mounts() || !private_dir(MOUNT_DIR, &fd)) {
        return -1;
    }
    close(fd);
    if (!writable) {
        flags |= MS_RDONLY;
        options = "noload";
    }
    if (!mount_primary(&device, flags, options)) {
        return -1;
    }

    fd = open(MOUNT_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && !fstat(fd, &st) && st.st_dev == device) {
        return fd;
    }
    if (fd >= 0) {
        close(fd);
    }
    umount(MOUNT_DIR);
    return -1;
}

bool target_unmount(int root) {

    bool ok = !syncfs(root);

    if (close(root)) {
        ok = false;
    }
    return !umount(MOUNT_DIR) && ok;
}
