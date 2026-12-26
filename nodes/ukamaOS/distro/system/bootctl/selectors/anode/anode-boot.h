/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Included by the ANode eMMC U-Boot build, before main_loop(). */

#include <asm/cache.h>
#include <cli.h>
#include <command.h>
#include <console.h>
#include <env.h>
#include <linux/string.h>
#include <malloc.h>
#include <stdio.h>
#include <u-boot/crc.h>

#include "anode-config.h"

#define ANODE_BASE "panic=5 ukama.board=anode "
#define ANODE_A ANODE_BASE "root=" ANODE_ROOT " rootfstype=ext4 rw " \
    "ukama.root=A ukama.state="
#define ANODE_B ANODE_BASE "rdinit=" ANODE_INIT " ro ukama.root=B " \
    "ukama.state=recovery0"

static bool anode_equal(const char *key, const char *expected)
{
    const char *value = env_get(key);

    return value && !strcmp(value, expected);
}

/* A redundant MMC slot starts with a CRC and one generation byte. */
static int anode_serial(unsigned char *slot, unsigned long offset)
{
    char cmd[80] = {0};
    unsigned int size = CONFIG_ENV_SIZE;
    unsigned int crc = 0;

    snprintf(cmd, sizeof(cmd), "mmc read %lx %lx %x", (unsigned long)slot,
             offset / 512, size / 512);
    if (run_command(cmd, 0))
        return -1;

    memcpy(&crc, slot, sizeof(crc));
    if (crc != crc32(0, slot + 5, size - 5))
        return -1;

    return slot[4];
}

/* One damaged copy could hide a more recent request to boot B. */
static int anode_reload(void)
{
    unsigned char *slot = NULL;
    int first = -1;
    int second = -1;

    if (run_command("mmc dev " ANODE_MMC " 0", 0))
        return -1;
    if (run_command("part start mmc " ANODE_MMC " 1 anode_p1", 0))
        return -1;
    if (env_get_hex("anode_p1", 0) != ANODE_P1_START)
        return -1;

    slot = memalign(ARCH_DMA_MINALIGN, CONFIG_ENV_SIZE);
    if (!slot)
        return -1;

    first = anode_serial(slot, CONFIG_ENV_OFFSET);
    second = anode_serial(slot, CONFIG_ENV_OFFSET_REDUND);
    free(slot);

    if (first < 0 || second < 0)
        return -1;
    if (env_load())
        return -1;
    if ((unsigned char)(first + 1) == second)
        return second;
    if ((unsigned char)(second + 1) == first)
        return first;

    return -1;
}

/* UKB1 stores a generation, numeric boot mode and tries after the magic.
 * If Linux never started, normal1 may still carry the previous record.
 */
static const char *anode_next(const char *state, const char *record)
{
    const char *mode = strchr(record + 5, ' ');
    bool ready = false;
    bool confirmed = false;
    bool remaining = false;

    if (!mode || mode == record + 5)
        return "recovery0";

    ready = !strncmp(mode, " 1 2 ", 5);
    confirmed = !strncmp(mode, " 6 2 ", 5);
    if (ready && !strcmp(state, "ready2"))
        return "normal1";
    if (confirmed && !strcmp(state, "confirmed2"))
        return "normal1";
    remaining = ready || confirmed || !strncmp(mode, " 2 1 ", 5);
    if (remaining && !strcmp(state, "normal1"))
        return "normal0";
    if (!strcmp(state, "armed1") && !strncmp(mode, " 4 1 ", 5))
        return "trial0";

    return "recovery0";
}

/* Verify the same encoded bytes and FNV-1a checksum used by bootctl. */
static bool anode_decode(const char *hex, char *record, size_t size)
{
    const char *digits = "0123456789abcdef";
    const char *hi = NULL;
    const char *lo = NULL;
    unsigned int hash = 2166136261U;
    char suffix[11] = {0};
    size_t len = strlen(hex);
    size_t i = 0;

    if (len % 2 || len / 2 >= size || len / 2 < 28)
        return false;
    len /= 2;
    for (i = 0; i < len; i++) {
        hi = strchr(digits, hex[2 * i]);
        lo = strchr(digits, hex[2 * i + 1]);
        if (!hi || !lo)
            return false;
        record[i] = (hi - digits) * 16 + (lo - digits);
        if (!record[i])
            return false;
    }
    if (strncmp(record, "UKB1 ", 5))
        return false;
    for (i = 0; i < len - 10; i++)
        hash = (hash ^ (unsigned char)record[i]) * 16777619U;
    snprintf(suffix, sizeof(suffix), " %08x\n", hash);
    return !strcmp(suffix, record + len - 10);
}

/* Charge and verify the attempt before the first read from A. */
static const char *anode_consume(bool force_b)
{
    char record[384] = {0};
    char hex[2 * sizeof(record) + 1] = {0};
    const char *state = NULL;
    const char *value = NULL;
    const char *next = "recovery0";
    int serial = -1;

    serial = anode_reload();
    if (serial < 0 || env_get("ukama_factory"))
        return NULL;

    state = env_get("ukama_state");
    if (!state || !anode_equal("ukama_mirror", state))
        return NULL;
    if (!strcmp(state, "recovery0"))
        return NULL;

    value = env_get("ukama_record");
    if (!value || !anode_decode(value, record, sizeof(record)))
        return NULL;
    strcpy(hex, value);
    if (!force_b)
        next = anode_next(state, record);

    if (env_set("ukama_state", next))
        return NULL;
    if (env_set("ukama_mirror", next))
        return NULL;
    if (env_save())
        return NULL;
    if (anode_reload() != (unsigned char)(serial + 1))
        return NULL;

    if (!anode_equal("ukama_state", next))
        return NULL;
    if (!anode_equal("ukama_mirror", next))
        return NULL;
    if (!anode_equal("ukama_record", hex))
        return NULL;
    if (!strcmp(next, "recovery0"))
        return NULL;

    return next;
}

static void anode_production(const char *state)
{
    char args[sizeof(ANODE_A) + 16] = {0};

    snprintf(args, sizeof(args), ANODE_A "%s", state);
    if (env_set("bootargs", args))
        return;
    if (run_command("ext4load mmc " ANODE_MMC ":2 " ANODE_KERNEL
                    " " ANODE_A_KERNEL, 0))
        return;
    if (run_command("ext4load mmc " ANODE_MMC ":2 " ANODE_DTB
                    " " ANODE_A_DTB, 0))
        return;

    run_command("bootz " ANODE_KERNEL " - " ANODE_DTB, 0);
}

static void anode_recovery(void)
{
    if (run_command("mmc dev " ANODE_MMC " 0", 0))
        return;
    if (env_set("bootargs", ANODE_B))
        return;
    if (run_command("fatload mmc " ANODE_MMC ":1 " ANODE_KERNEL
                    " " ANODE_B_KERNEL, 0))
        return;
    if (run_command("fatload mmc " ANODE_MMC ":1 " ANODE_DTB
                    " " ANODE_B_DTB, 0))
        return;
    if (run_command("fatload mmc " ANODE_MMC ":1 " ANODE_RAMDISK
                    " " ANODE_B_RAMDISK, 0))
        return;

    run_command("bootz " ANODE_KERNEL " " ANODE_RAMDISK " " ANODE_DTB, 0);
}

static void __attribute__((noreturn)) anode_boot(void)
{
    const char *state = NULL;

    disable_ctrlc(1);
    state = anode_consume(false);
    if (state) {
        anode_production(state);
        anode_consume(true);
    }
    anode_recovery();

    /* Neither boot path transferred control. Never enter the CLI. */
    run_command("reset", 0);
    for (;;)
        ;
}
