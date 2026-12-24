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
BOARD       ?= auto
PREFIX      ?= /usr
DESTDIR     ?= $(INSTALL_DIR)
SBINDIR     ?= $(PREFIX)/sbin
BOOTCTL     ?= $(SBINDIR)/bootctl
INSTALL     ?= install
CFLAGS      ?= -O2 -g
INIT        ?= $(if $(filter com,$(BOARD)),systemd,openrc)
ROOTFS      ?= A
MODE        ?= observe

# Paths on the target. DESTDIR is used only when copying files.
RUN_DIR     ?= /run
DATA_DIR    ?= /ukama/data
SYS_DIR     ?= /sys
LIVE_PROC   ?= /proc
WATCHDOG    ?= /dev/watchdog0
REBOOT      ?= /sbin/reboot
STARTER     ?= starterd
RECOVERY    ?= recovery
OPENRC_RUN  ?= /sbin/openrc-run
OPENRC_DIR  ?= /etc/init.d
SYSTEMD_DIR ?= /etc/systemd/system
RECOVERY_HEARTBEAT ?= $(RUN_DIR)/recovery/heartbeat

ifeq ($(INIT),systemd)
MANAGER     ?= $(PREFIX)/bin/systemctl
STARTER_BIN ?= /opt/ukama/starterd/sbin/starter.d
else ifeq ($(INIT),openrc)
MANAGER     ?= /sbin/rc-service
STARTER_BIN ?= /sbin/starter.d
else
$(error INIT must be systemd or openrc)
endif

# Durations in seconds. A zero watchdog setting retains the driver timeout.
POLL_SEC     ?= 2
START_SEC    ?= 90
STALL_SEC    ?= 30
STABLE_SEC   ?= 10
RESTART_SEC  ?= 30
MAX_RESTARTS ?= 3
WINDOW_SEC   ?= 300
BOOT_SEC     ?= 300
RESET_SEC    ?= 300
MAX_RESETS   ?= 3
STOP_SEC     ?= 15
WATCHDOG_SEC ?= 0

PATHS = RUN_DIR DATA_DIR SYS_DIR LIVE_PROC WATCHDOG REBOOT MANAGER
PATHS += INIT STARTER RECOVERY STARTER_BIN RECOVERY_HEARTBEAT
LIMITS = POLL_SEC START_SEC STALL_SEC STABLE_SEC RESTART_SEC MAX_RESTARTS
LIMITS += WINDOW_SEC BOOT_SEC RESET_SEC MAX_RESETS STOP_SEC WATCHDOG_SEC

INCLUDES = -Iinc -Ibuild -I$(BOOTCTL_DIR)/inc -D_GNU_SOURCE
INCLUDES += $(addprefix -I,$(VENDOR_INC))
LIBPATHS = $(addprefix -L,$(VENDOR_LIB) $(VENDOR_LIB64))
WARNINGS = -Wall -Wextra -Wdeclaration-after-statement
OBJECTS = build/main.o build/monitor.o build/probe.o build/peer.o
OBJECTS += build/control.o build/history.o build/watchdog.o
BOOTLIB = $(BOOTCTL_DIR)/libbootctl.a
SERVICE = $(if $(filter B,$(ROOTFS)),$(RECOVERY),$(STARTER))
ADOPT =
ifeq ($(MODE),active)
ifneq ($(BOARD),cnode)
ADOPT = ExecStartPre=-$(BOOTCTL) adopt
endif
endif

ifneq ($(filter install-service,$(MAKECMDGOALS)),)
ifeq ($(BOARD),auto)
$(error Specify BOARD=com, cnode or anode)
endif
ifneq ($(words $(filter A B,$(ROOTFS))),1)
$(error ROOTFS must be A or B)
endif
ifneq ($(words $(filter observe active,$(MODE))),1)
$(error MODE must be observe or active)
endif
ifneq ($(words $(ROOTFS) $(MODE)),2)
$(error Specify one ROOTFS and one MODE)
endif
endif

.PHONY: all install install-service clean FORCE
all: healthd

healthd: $(OBJECTS) $(BOOTLIB)
	$(CC) $(LDFLAGS) $(LIBPATHS) -o $@ $^ -lcurl -ljansson $(LDLIBS)

$(BOOTLIB): FORCE
	$(MAKE) -C "$(BOOTCTL_DIR)" BOARD=$(BOARD) DATA_DIR="$(DATA_DIR)" \
		RUN_DIR="$(RUN_DIR)" libbootctl.a

build/%.o: src/%.c build/settings.h
	$(CC) $(CPPFLAGS) $(INCLUDES) $(CFLAGS) $(WARNINGS) -std=gnu11 \
		-MMD -MP -c $< -o $@

build/settings.h: FORCE
	@mkdir -p build
	@printf '%s\n' $(foreach k,$(PATHS),'#define HEALTH_$(k) "$($k)"') \
		> $@.tmp
	@printf '%s\n' $(foreach k,$(LIMITS),'#define HEALTH_$(k) $($k)') \
		>> $@.tmp
	@cmp -s $@.tmp $@ || mv -f $@.tmp $@
	@rm -f $@.tmp

install: all
	$(INSTALL) -d "$(DESTDIR)$(SBINDIR)"
	$(INSTALL) -m 0755 healthd "$(DESTDIR)$(SBINDIR)/"

# Stage one foreground service. The image builder enables it at integration.
install-service: install
	sed -e 's|@SBINDIR@|$(SBINDIR)|g' -e 's|@ROOT@|$(ROOTFS)|g' \
		-e 's|@MODE@|$(MODE)|g' -e 's|@RUN@|$(RUN_DIR)|g' \
		-e 's|@OPENRC@|$(OPENRC_RUN)|g' -e 's|@BOARD@|$(BOARD)|g' \
		-e 's|@SERVICE@|$(SERVICE)|g' -e 's|@ADOPT@|$(ADOPT)|g' \
		-e 's|@BOOTCTL@|$(BOOTCTL)|g' \
		service/$(INIT).in > build/$(INIT)
ifeq ($(INIT),systemd)
	$(INSTALL) -d "$(DESTDIR)$(SYSTEMD_DIR)"
	$(INSTALL) -m 0644 build/systemd \
		"$(DESTDIR)$(SYSTEMD_DIR)/healthd.service"
else
	$(INSTALL) -d "$(DESTDIR)$(OPENRC_DIR)"
	$(INSTALL) -m 0755 build/openrc "$(DESTDIR)$(OPENRC_DIR)/healthd"
endif

clean:
	$(RM) -r build
	$(RM) healthd

-include $(OBJECTS:.o=.d)
