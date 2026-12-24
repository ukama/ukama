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
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define GRUB_FILE  BCTL_DATA_DIR BCTL_COM_GRUBENV
#define TEXT_SIZE  (2 * RECORD_SIZE + 1)

typedef struct {
    char factory[24];
    char state[16];
    char mirror[16];
    char record[TEXT_SIZE];
} Environment;

static const char digits[] = "0123456789abcdef";

static bool field(char *dest, size_t size, const char *value) {

    if (*dest || !*value || strlen(value) >= size) {
        return false;
    }
    strcpy(dest, value);
    return true;
}

static bool parse(char *line, bool anode, Environment *env) {

    char *value = strchr(line, '=');

    if (!value) {
        return false;
    }
    *value = '\0';
    value++;

    if (!strcmp(line, "ukama_state")) {
        return field(env->state, sizeof(env->state), value);
    }
    if (!strcmp(line, "ukama_mirror")) {
        return field(env->mirror, sizeof(env->mirror), value);
    }
    if (!strcmp(line, "ukama_record")) {
        return field(env->record, sizeof(env->record), value);
    }
    if (anode && !strcmp(line, "ukama_factory")) {
        return field(env->factory, sizeof(env->factory), value);
    }

    /* U-Boot may also save unrelated environment variables. */
    return anode && strncmp(line, "ukama_", 6);
}

static bool check_grub(void) {

    struct stat st = {0};

    if (lstat(GRUB_FILE, &st)) {
        return false;
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1 ||
        st.st_size != 1024 || (st.st_mode & 0022)) {
        errno = EINVAL;
        return false;
    }

    return true;
}

static bool fetch(const Board *board, Environment *env) {

    char *grub[] = {BCTL_GRUB_EDITENV, GRUB_FILE, "list", NULL};
    char *fw[] = {BCTL_FW_PRINTENV, "-c", BCTL_FW_CONFIG,
                  "-l", RUNTIME_DIR, NULL};
    char text[65536] = {0};
    char *tail = NULL;
    char *line = NULL;

    if (!board->anode && !check_grub()) {
        return false;
    }
    if (!run_tool(board->anode ? fw : grub, NULL, text, sizeof(text))) {
        return false;
    }

    line = strtok_r(text, "\n", &tail);
    while (line) {
        if (!parse(line, board->anode, env)) {
            errno = EBADMSG;
            return false;
        }
        line = strtok_r(NULL, "\n", &tail);
    }
    return true;
}

bool env_empty(const Board *board) {

    Environment env = {0};

    if (!fetch(board, &env) || *env.state || *env.mirror || *env.record) {
        return false;
    }

    return !board->anode || !strcmp(env.factory, "unprovisioned");
}

static bool unpack(const Environment *env, BootState *state) {

    char record[RECORD_SIZE + 1] = {0};
    const char *high = NULL;
    const char *low = NULL;
    size_t length = strlen(env->record);
    size_t i = 0;

    errno = EBADMSG;
    if (*env->factory || !length || length % 2) {
        return false;
    }
    if (strcmp(env->state, env->mirror) || !*env->state) {
        return false;
    }

    for (i = 0; i < length; i += 2) {
        high = strchr(digits, env->record[i]);
        low = strchr(digits, env->record[i + 1]);
        if (!high || !low) {
            return false;
        }
        record[i / 2] = (char)((high - digits) * 16 + (low - digits));
    }

    return record_decode(record, length / 2, state);
}

static bool matches(const Environment *env, const BootState *state) {

    char name[16] = {0};

    snprintf(name, sizeof(name), "%s%u", boot_mode(state->mode), state->tries);
    return !strcmp(env->state, name) && !strcmp(env->mirror, name);
}

bool env_load(const Board *board, BootState *state) {

    Environment env = {0};

    if (!fetch(board, &env)) {
        return false;
    }
    if (!unpack(&env, state) || !matches(&env, state)) {
        errno = EBADMSG;
        return false;
    }

    return true;
}

static bool persist_anode(const char *name, const char *hex) {

    char *fw[] = {BCTL_FW_SETENV, "-c", BCTL_FW_CONFIG, "-l", RUNTIME_DIR,
                  "-s", "-", NULL};
    char script[TEXT_SIZE + 140] = {0};
    const char *clear = "";
    int n = 0;

    if (!strcmp(name, "ready2")) {
        clear = "ukama_factory\n";
    }

    /* Commit all fields with one redundant environment update. */
    n = snprintf(script, sizeof(script),
                 "%sukama_state %s\nukama_mirror %s\nukama_record %s\n",
                 clear, name, name, hex);
    if (n <= 0 || (size_t)n >= sizeof(script)) {
        return false;
    }

    return run_tool(fw, script, NULL, 0);
}

static bool persist_com(const char *name, const char *hex) {

    char state[40] = {0};
    char mirror[40] = {0};
    char record[TEXT_SIZE + 20] = {0};
    char *args[] = {BCTL_GRUB_EDITENV, GRUB_FILE, "set", state, mirror,
                    record, NULL};
    int fd = -1;
    bool ok = false;

    snprintf(state, sizeof(state), "ukama_state=%s", name);
    snprintf(mirror, sizeof(mirror), "ukama_mirror=%s", name);
    snprintf(record, sizeof(record), "ukama_record=%s", hex);

    if (!check_grub() || !run_tool(args, NULL, NULL, 0)) {
        return false;
    }
    fd = open(GRUB_FILE, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    ok = !fsync(fd);
    return !close(fd) && ok;
}

bool env_save(const Board *board, const BootState *state) {

    Environment check = {0};
    char name[16] = {0};
    char text[RECORD_SIZE] = {0};
    char hex[TEXT_SIZE] = {0};
    unsigned char byte = 0;
    int n = record_encode(state, text);
    int i = 0;
    bool ok = false;

    if (n <= 0) {
        errno = EINVAL;
        return false;
    }

    for (i = 0; i < n; i++) {
        byte = (unsigned char)text[i];
        hex[2 * i] = digits[byte >> 4];
        hex[2 * i + 1] = digits[byte & 15];
    }
    snprintf(name, sizeof(name), "%s%u", boot_mode(state->mode), state->tries);

    if (board->anode) {
        ok = persist_anode(name, hex);
    } else {
        ok = persist_com(name, hex);
    }
    if (!ok || !fetch(board, &check)) {
        return false;
    }
    if (*check.factory || !matches(&check, state) ||
        strcmp(hex, check.record)) {
        errno = EIO;
        return false;
    }
    return true;
}

static bool enter_a(const char *selection, BootState *state) {

    unsigned tries = 0;

    if (state->mode == BOOT_ARMED && !strcmp(selection, "trial0")) {
        state->mode = BOOT_TRIAL;
        state->tries = 0;
        return true;
    }

    if (state->mode != BOOT_READY && state->mode != BOOT_CONFIRMED &&
        state->mode != BOOT_NORMAL) {
        return false;
    }
    if (strcmp(selection, "normal0") && strcmp(selection, "normal1")) {
        return false;
    }

    /* An earlier boot may have failed before Linux ran this step. */
    tries = selection[6] - '0';
    if (state->tries <= tries) {
        return false;
    }
    state->tries = tries;
    state->mode = BOOT_NORMAL;
    return true;
}

bool env_adopt(const Board *board, BootState *state) {

    Environment env = {0};

    if (!fetch(board, &env) || !unpack(&env, state)) {
        return false;
    }

    errno = ESTALE;
    if (!strcmp(board->id, state->bootId)) {
        return matches(&env, state);
    }
    if (board->root == 'A') {
        if (strcmp(board->selection, env.state)) {
            return false;
        }
        return enter_a(board->selection, state);
    }

    if (strcmp(board->selection, "recovery0")) {
        return false;
    }

    if (state->mode == BOOT_ARMED || state->mode == BOOT_TRIAL) {
        strcpy(state->reason, "trial-failed");
    } else if (state->mode != BOOT_REQUESTED &&
               state->mode != BOOT_RECOVERY) {
        strcpy(state->reason, "boot-failed");
    }

    state->mode = BOOT_RECOVERY;
    state->tries = 0;
    return true;
}
