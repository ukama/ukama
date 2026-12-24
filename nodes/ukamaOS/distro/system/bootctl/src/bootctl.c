/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include "boot_internal.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

/* All readers and writers take the same board lock. One boot ID owns a
 * selection until the next reset. Never update an earlier boot's record.
 */
static int finish(Board *board, bool ok) {

    int error = errno;

    close(board->dir);
    if (!ok) {
        errno = error ? error : EIO;
        return -1;
    }

    return 0;
}

static bool load(const Board *board, BootState *state) {

    if (board->cnode) {
        return cnode_load(board->dir, state);
    }
    return env_load(board, state);
}

static bool save(const Board *board, BootState *state) {

    if (state->generation == UINT64_MAX) {
        errno = EOVERFLOW;
        return false;
    }

    state->generation++;
    errno = 0;
    if (board->cnode) {
        return cnode_save(board->dir, state);
    }
    return env_save(board, state);
}

static bool running(const Board *board, const BootState *state) {

    if (strcmp(state->bootId, board->id)) {
        return false;
    }
    if (state->mode == BOOT_RECOVERY || state->mode == BOOT_ARMED) {
        return board->root == 'B';
    }
    return board->root == 'A';
}

static int current(Board *board, BootState *state) {

    if (!board_open(board, false)) {
        return -1;
    }

    errno = 0;
    if (!load(board, state)) {
        return finish(board, false);
    }
    if (state->mode == BOOT_READY && !board->root) {
        return 0;
    }
    if (!running(board, state)) {
        errno = ESTALE;
        return finish(board, false);
    }

    return 0;
}

int bootctl_status(BootState *state) {

    Board board = {0};

    if (!state) {
        errno = EINVAL;
        return -1;
    }

    *state = (BootState){0};
    if (current(&board, state)) {
        return -1;
    }

    strcpy(state->board, board.name);
    state->current = board.root ? board.root : '-';
    state->next = state->tries ? 'A' : 'B';
    return finish(&board, true);
}

int bootctl_init(const char *release) {

    Board board = {0};
    BootState state = {0};
    bool ok = false;

    if (!boot_token(state.release, sizeof(state.release), release)) {
        errno = EINVAL;
        return -1;
    }
    if (!board_open(&board, true)) {
        return -1;
    }
    if (board.root) {
        errno = EPERM;
        return finish(&board, false);
    }

    if (!board.cnode && !env_empty(&board)) {
        errno = EEXIST;
        return finish(&board, false);
    }

    state.mode = BOOT_READY;
    state.tries = BOOT_ATTEMPTS;
    strcpy(state.bootId, "-");
    strcpy(state.reason, "-");
    if (board.cnode) {
        state.generation = 1;
        ok = cnode_init(board.dir, &state);
    } else {
        ok = save(&board, &state);
    }
    return finish(&board, ok);
}

int bootctl_confirm(void) {

    Board board = {0};
    BootState state = {0};
    bool ok = false;

    if (current(&board, &state)) {
        return -1;
    }
    if (state.mode != BOOT_NORMAL && state.mode != BOOT_TRIAL &&
        state.mode != BOOT_CONFIRMED) {
        errno = EPERM;
        return finish(&board, false);
    }
    if (!board_release(state.release)) {
        return finish(&board, false);
    }
    if (state.mode == BOOT_CONFIRMED) {
        return finish(&board, true);
    }

    state.mode = BOOT_CONFIRMED;
    state.tries = BOOT_ATTEMPTS;
    ok = save(&board, &state);
    return finish(&board, ok);
}

int bootctl_recovery(const char *reason) {

    Board board = {0};
    BootState state = {0};
    bool ok = false;

    if (current(&board, &state)) {
        return -1;
    }
    if (board.root != 'A') {
        errno = EPERM;
        return finish(&board, false);
    }
    if (state.mode == BOOT_REQUESTED) {
        return finish(&board, true);
    }
    if (!boot_token(state.reason, sizeof(state.reason), reason)) {
        errno = EINVAL;
        return finish(&board, false);
    }

    state.mode = BOOT_REQUESTED;
    state.tries = 0;
    ok = save(&board, &state);
    return finish(&board, ok);
}

int bootctl_trial(const char *release, uint64_t repairId) {

    Board board = {0};
    BootState state = {0};
    bool ok = false;

    if (current(&board, &state)) {
        return -1;
    }
    if (state.mode != BOOT_RECOVERY || repairId <= state.repair) {
        errno = EPERM;
        return finish(&board, false);
    }
    if (!boot_token(state.release, sizeof(state.release), release)) {
        errno = EINVAL;
        return finish(&board, false);
    }

    state.mode = BOOT_ARMED;
    state.tries = 1;
    state.repair = repairId;
    strcpy(state.reason, "-");
    ok = save(&board, &state);
    return finish(&board, ok);
}

/* On CNode the initramfs is the selector. A failed save always means B. */
int boot_select(char *root) {

    Board board = {0};
    BootState state = {0};
    char target = 'B';

    *root = 'B';
    if (!board_open(&board, false)) {
        return -1;
    }
    if (!board.cnode || board.root) {
        errno = EPERM;
        return finish(&board, false);
    }

    errno = 0;
    if (!load(&board, &state)) {
        return finish(&board, false);
    }
    if (!strcmp(state.bootId, board.id)) {
        errno = EALREADY;
        return finish(&board, false);
    }

    if (state.tries) {
        state.mode = state.mode == BOOT_ARMED ? BOOT_TRIAL : BOOT_NORMAL;
        state.tries--;
        target = 'A';
    } else {
        if (state.mode == BOOT_TRIAL) {
            strcpy(state.reason, "trial-failed");
        }
        if (state.mode == BOOT_NORMAL) {
            strcpy(state.reason, "boot-failed");
        }
        state.mode = BOOT_RECOVERY;
    }

    strcpy(state.bootId, board.id);
    if (!save(&board, &state) || !board_mark(&board, target)) {
        return finish(&board, false);
    }

    *root = target;
    return finish(&board, true);
}

/* The production filesystem could not be mounted by the initramfs. */
int boot_fallback(void) {

    Board board = {0};
    BootState state = {0};
    bool ok = false;

    if (current(&board, &state)) {
        return -1;
    }
    if (!board.cnode ||
        (state.mode != BOOT_NORMAL && state.mode != BOOT_TRIAL)) {
        errno = EPERM;
        return finish(&board, false);
    }

    state.mode = BOOT_RECOVERY;
    state.tries = 0;
    strcpy(state.reason, "mount-failed");
    ok = save(&board, &state) && board_mark(&board, 'B');
    return finish(&board, ok);
}

/* GRUB and U-Boot already spent the attempt before starting Linux. */
int boot_adopt(void) {

    Board board = {0};
    BootState state = {0};
    bool ok = false;

    if (!board_open(&board, false)) {
        return -1;
    }
    if (board.cnode || !board.root) {
        errno = EPERM;
        return finish(&board, false);
    }

    errno = 0;
    if (!env_adopt(&board, &state)) {
        return finish(&board, false);
    }
    if (!strcmp(board.id, state.bootId)) {
        ok = running(&board, &state);
        return finish(&board, ok);
    }

    strcpy(state.bootId, board.id);
    ok = save(&board, &state);
    return finish(&board, ok);
}
