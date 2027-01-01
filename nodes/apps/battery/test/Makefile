# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

CC ?= cc

TEST_FLAGS := -std=gnu11
TEST_FLAGS += -O2
TEST_FLAGS += -Wall
TEST_FLAGS += -Wextra
TEST_FLAGS += -Werror
TEST_FLAGS += -pthread
TEST_FLAGS += -I../inc

ifeq ($(SANITIZE),1)
TEST_FLAGS += -g
TEST_FLAGS += -fsanitize=address,undefined
TEST_FLAGS += -fno-omit-frame-pointer
TEST_FLAGS += -no-pie
endif

.PHONY: all check check-api host clean
all: can_peer

can_peer: can_peer.c
	$(CC) $(TEST_FLAGS) $< -o $@

check:
	@CC="$(CC)" bash run.sh core

check-api: check
	@CC="$(CC)" bash run.sh api

host: can_peer
	@CC="$(CC)" bash run.sh host

clean:
	rm -f can_peer battery-host
