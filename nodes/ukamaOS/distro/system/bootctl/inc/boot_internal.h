/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BOOT_INTERNAL_H
#define BOOT_INTERNAL_H

#include "bootctl.h"
#include "settings.h"

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define RECORD_SIZE 384
#define BOOT_DIR    BCTL_DATA_DIR "/boot"
#define STATE_DIR   BOOT_DIR "/state"
#define RUNTIME_DIR BCTL_RUN_DIR "/bootctl"

typedef struct {
    char name[8];
    char id[65];
    char root;
    char selection[16];
    int dir;
    bool cnode;
    bool anode;
} Board;

bool board_open(Board *board, bool factory);
bool board_mark(const Board *board, char root);
bool board_release(const char *expected);

bool boot_token(char *dest, size_t size, const char *value);
const char *boot_mode(BootMode mode);
int record_encode(const BootState *state, char *out);
bool record_decode(const char *buf, ssize_t length, BootState *state);

bool cnode_init(int dir, const BootState *state);
bool cnode_load(int dir, BootState *state);
bool cnode_save(int dir, const BootState *state);

bool env_empty(const Board *board);
bool env_load(const Board *board, BootState *state);
bool env_save(const Board *board, const BootState *state);
bool env_adopt(const Board *board, BootState *state);
bool run_tool(char **args, const char *input, char *output, size_t size);

/* Only early boot uses these entry points. */
int boot_select(char *root);
int boot_fallback(void);
int boot_adopt(void);

#endif
