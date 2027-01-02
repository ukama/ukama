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

REPLAY_SRC := bench/replay.c
REPLAY_SRC += ../src/drv_pylontech.c
REPLAY_SRC += ../src/metrics_store.c
REPLAY_SRC += ../src/limits.c
REPLAY_SRC += ../src/alarms.c
REPLAY_SRC += ../src/jserdes.c

REPLAY_LDFLAGS := -Wl,--wrap=clock_gettime
REPLAY_LIBS    := -ljansson

.PHONY: all check check-api check-bench host clean
all: can_peer

can_peer: can_peer.c
	$(CC) $(TEST_FLAGS) $< -o $@

check:
	@CC="$(CC)" bash run.sh core

check-api: check
	@CC="$(CC)" bash run.sh api

bench/replay: $(REPLAY_SRC) $(wildcard ../inc/*.h)
	$(CC) $(CPPFLAGS) $(TEST_FLAGS) $(REPLAY_SRC) $(LDFLAGS) \
	    $(REPLAY_LDFLAGS) $(REPLAY_LIBS) -o $@

check-bench: bench/replay
	bash -n bench/capture-can.sh
	python3 -B bench/test_replay.py

host: can_peer
	@CC="$(CC)" bash run.sh host

clean:
	rm -f can_peer battery-host bench/replay
