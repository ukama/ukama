# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

.DEFAULT_GOAL := all

UKAMA_CONFIG ?= ../../../config.mk
ifneq ($(wildcard $(UKAMA_CONFIG)),)
include $(UKAMA_CONFIG)
endif

ifeq ($(origin CC),default)
CC = $(CROSS_COMPILE)gcc
endif

BOOTCTL_DIR ?= ../bootctl
STARTER_DIR ?= ../starterd
PLATFORM_INC_SYS ?= ../../platform/sys/inc
BOARD       ?= auto
PREFIX      ?= /usr
DESTDIR     ?= $(INSTALL_DIR)
SBINDIR     ?= $(PREFIX)/sbin
INSTALL     ?= install
CFLAGS      ?= -O2 -g
INIT        ?= $(if $(filter com,$(BOARD)),systemd,openrc)

# Target paths in B. Only install rules use DESTDIR.
ROOT_DIR    ?= /
RUN_DIR     ?= /run
DATA_DIR    ?= /ukama/data
SYS_DIR     ?= /sys
PROC_DIR    ?= /proc
LIVE_PROC   ?= /proc
A_DEVICE    ?= /dev/disk/by-partlabel/UKAMA_A
A_UUID      ?= $(COM_A_UUID)
NODE_ID_FILE ?= /ukama/nodeid
PUBLIC_KEY  ?= /etc/ukama/recovery.pub
LOCAL_DIR   ?= $(PREFIX)/share/ukama/recovery
CA_FILE     ?=
REBOOT      ?= /sbin/reboot
OPENRC_RUN  ?= /sbin/openrc-run
OPENRC_DIR  ?= /etc/init.d
SYSTEMD_DIR ?= /etc/systemd/system
BACKEND_ENV ?= /etc/ukama/backend.env

# Paths relative to the offline production root.
RELEASE_FILE  ?= /etc/ukama/release-id
MANIFEST_FILE ?= /ukama/manifest.json
APPS_DIR      ?= /ukama/apps
STATE_DIR     ?= /ukama/state/starterd

INTERVAL_SEC  ?= 2
POLL_SEC      ?= 30
RETRY_SEC     ?= 60
CONNECT_SEC   ?= 10
DOWNLOAD_SEC  ?= 3600
RESERVE_BYTES ?= 67108864

PATHS = ROOT_DIR RUN_DIR DATA_DIR SYS_DIR A_DEVICE A_UUID REBOOT
PATHS += NODE_ID_FILE PUBLIC_KEY LOCAL_DIR CA_FILE RELEASE_FILE
PATHS += MANIFEST_FILE APPS_DIR STATE_DIR LIVE_PROC
LIMITS = INTERVAL_SEC POLL_SEC RETRY_SEC CONNECT_SEC DOWNLOAD_SEC RESERVE_BYTES

INCLUDES = -Iinc -Ibuild -I$(BOOTCTL_DIR)/inc -I$(STARTER_DIR)/inc
INCLUDES += $(addprefix -I,$(VENDOR_INC) $(PLATFORM_INC_SYS))
LIBPATHS = $(addprefix -L,$(VENDOR_LIB) $(VENDOR_LIB64))
WARNINGS = -Wall -Wextra -Wdeclaration-after-statement
DEFINES = -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64
OBJECTS = build/main.o build/files.o build/request.o build/artifact.o
OBJECTS += build/target.o build/app.o build/app_unpack.o build/repair.o
OBJECTS += build/backend.o build/report.o
BOOTLIB = $(BOOTCTL_DIR)/libbootctl.a
LIBS = -lcurl -larchive -lcrypto -lz -ljansson

.PHONY: all clean install install-service FORCE
all: recovery

recovery: $(OBJECTS) $(BOOTLIB)
	$(CC) $(LDFLAGS) $(LIBPATHS) -o $@ $^ $(LIBS) $(LDLIBS)

$(BOOTLIB): FORCE
	$(MAKE) -C "$(BOOTCTL_DIR)" BOARD=$(BOARD) DATA_DIR="$(DATA_DIR)" \
		RUN_DIR="$(RUN_DIR)" PROC_DIR="$(PROC_DIR)" libbootctl.a

# Use Starter's archive checks without linking its supervisor or WIMC.
vpath app_unpack.c $(STARTER_DIR)/src
vpath backend.c $(STARTER_DIR)/src

build/%.o: %.c build/settings.h
	$(CC) $(CPPFLAGS) $(DEFINES) $(INCLUDES) $(CFLAGS) $(WARNINGS) \
		-std=gnu11 -MMD -MP -c $< -o $@

vpath %.c src

build/settings.h: FORCE
	@mkdir -p build
	@printf '%s\n' $(foreach k,$(PATHS),'#define REC_$(k) "$($k)"') \
		> $@.tmp
	@printf '%s\n' $(foreach k,$(LIMITS),'#define REC_$(k) $($k)') \
		>> $@.tmp
	@cmp -s $@.tmp $@ || mv -f $@.tmp $@
	@rm -f $@.tmp

install: all
	$(INSTALL) -d "$(DESTDIR)$(SBINDIR)"
	$(INSTALL) -m 0755 recovery "$(DESTDIR)$(SBINDIR)/"

install-service: install
	sed -e 's|@SBINDIR@|$(SBINDIR)|g' -e 's|@RUN@|$(RUN_DIR)|g' \
		-e 's|@OPENRC@|$(OPENRC_RUN)|g' \
		-e 's|@BACKEND_ENV@|$(BACKEND_ENV)|g' \
		service/$(INIT).in > build/$(INIT)
ifeq ($(INIT),systemd)
	$(INSTALL) -d "$(DESTDIR)$(SYSTEMD_DIR)"
	$(INSTALL) -m 0644 build/systemd \
		"$(DESTDIR)$(SYSTEMD_DIR)/recovery.service"
else ifeq ($(INIT),openrc)
	$(INSTALL) -d "$(DESTDIR)$(OPENRC_DIR)"
	$(INSTALL) -m 0755 build/openrc "$(DESTDIR)$(OPENRC_DIR)/recovery"
else
	$(error INIT must be systemd or openrc)
endif

clean:
	$(RM) -r build
	$(RM) recovery

-include $(OBJECTS:.o=.d)
