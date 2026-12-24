# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
# 
# Copyright (c) 2026-present, Ukama Inc.
# 

.DEFAULT_GOAL := all

# The same sources also build outside the full ukamaOS tree.
UKAMA_CONFIG ?= ../../../config.mk
ifneq ($(wildcard $(UKAMA_CONFIG)),)
include $(UKAMA_CONFIG)
endif

ifeq ($(origin CC),default)
CC = $(CROSS_COMPILE)gcc
endif
ifeq ($(origin AR),default)
AR = $(CROSS_COMPILE)ar
endif

BOARD      ?= auto
PREFIX     ?= /usr
DESTDIR    ?= $(INSTALL_DIR)
SBINDIR    ?= $(PREFIX)/sbin
LIBDIR     ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
INSTALL    ?= install
CFLAGS     ?= -O2 -g

# Target paths only. Never include the host's staging directory here.
DATA_DIR     ?= /ukama/data
RUN_DIR      ?= /run
PROC_DIR     ?= /proc
RELEASE_FILE ?= /etc/ukama/release-id
GRUB_EDITENV ?= $(PREFIX)/bin/grub-editenv
COM_GRUBENV  ?= /boot/grubenv
FW_PRINTENV  ?= $(SBINDIR)/fw_printenv
FW_SETENV    ?= $(SBINDIR)/fw_setenv
FW_CONFIG    ?= /etc/fw_env.config

SETTINGS = BOARD DATA_DIR RUN_DIR PROC_DIR RELEASE_FILE COM_GRUBENV
SETTINGS += GRUB_EDITENV FW_PRINTENV FW_SETENV FW_CONFIG

ifneq ($(words $(BOARD)),1)
$(error Select one target board)
endif
ifeq ($(filter auto com anode cnode,$(BOARD)),)
$(error BOARD must be auto, com, anode or cnode)
endif

WARNINGS = -Wall -Wextra -Wdeclaration-after-statement
INCLUDES = -Iinc -Ibuild -D_GNU_SOURCE
OBJECTS = build/bootctl.o build/board.o build/record.o build/cnode.o
OBJECTS += build/environment.o build/tool.o

.PHONY: all clean install FORCE
all: bootctl libbootctl.a

bootctl: build/main.o libbootctl.a
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

libbootctl.a: $(OBJECTS)
	$(AR) rcs $@ $^

build/%.o: src/%.c build/settings.h
	$(CC) $(CPPFLAGS) $(INCLUDES) $(CFLAGS) $(WARNINGS) -std=gnu11 \
		-MMD -MP -c $< -o $@

# Recompile when a board or target path changes between make invocations.
build/settings.h: FORCE
	@mkdir -p build
	@printf '%s\n' $(foreach k,$(SETTINGS),'#define BCTL_$(k) "$($k)"') \
		> $@.tmp
	@cmp -s $@.tmp $@ || mv -f $@.tmp $@
	@rm -f $@.tmp

install: all
	$(INSTALL) -d "$(DESTDIR)$(SBINDIR)" "$(DESTDIR)$(LIBDIR)"
	$(INSTALL) -d "$(DESTDIR)$(INCLUDEDIR)"
	$(INSTALL) -m 0755 bootctl "$(DESTDIR)$(SBINDIR)/"
	$(INSTALL) -m 0644 libbootctl.a "$(DESTDIR)$(LIBDIR)/"
	$(INSTALL) -m 0644 inc/bootctl.h "$(DESTDIR)$(INCLUDEDIR)/"

clean:
	$(RM) -r build
	$(RM) bootctl libbootctl.a

-include $(OBJECTS:.o=.d) build/main.d
