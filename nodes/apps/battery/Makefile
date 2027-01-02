# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

include ../../ukamaOS/config.mk

TARGET_EXEC  := battery.d
VERSION_FILE := version.h
ARTIFACTS    := $(TARGET_EXEC)

VENDOR_DIR   := $(UKAMAOS_ROOT)/distro/vendor
VENDOR_BUILD := $(VENDOR_DIR)/build
VENDOR_INC   := $(VENDOR_BUILD)/include
VENDOR_LIB   := $(VENDOR_BUILD)/lib
VENDOR_LIB64 := $(VENDOR_BUILD)/lib64

PLATFORM_DIR     := $(UKAMAOS_ROOT)/distro/platform
PLATFORM_INC_SYS := $(PLATFORM_DIR)/sys/inc
PLATFORM_INC_LOG := $(PLATFORM_DIR)/log/inc
PLATFORM_LIB     := $(PLATFORM_DIR)/build

ifneq ($(ALPINE_BUILD),1)
VENDOR_PKG := jansson
VENDOR_PKG += ulfius
endif

CFLAGS  += -std=gnu11
CFLAGS  += -g
CFLAGS  += -O0
CFLAGS  += -Wall
CFLAGS  += -Wextra
CFLAGS  += -pthread
CFLAGS  += -MMD
CFLAGS  += -MP
CFLAGS  += -I.
CFLAGS  += -Iinc
CFLAGS  += -I$(VENDOR_INC)
CFLAGS  += -I$(PLATFORM_INC_SYS)
CFLAGS  += -I$(PLATFORM_INC_LOG)

LDFLAGS += $(RPATH_FLAGS)
LDFLAGS += -L$(VENDOR_LIB)
LDFLAGS += -L$(VENDOR_LIB64)
LDFLAGS += -L$(PLATFORM_LIB)

LIBS := -lusys
LIBS += -lulfius
LIBS += -lorcania
LIBS += -lmicrohttpd
LIBS += -lgnutls
LIBS += -lnettle
LIBS += -lhogweed
LIBS += -lp11-kit
LIBS += -lz
LIBS += -ljansson
LIBS += -lcurl
LIBS += -lssl
LIBS += -lcrypto
LIBS += -lpthread
LIBS += -lm
ifneq ($(ALPINE_BUILD),1)
LIBS += -lyder
endif

CFILES   := $(wildcard src/*.c)
OBJFILES := $(CFILES:.c=.o)

.PHONY: all clean platform $(VENDOR_PKG)
all: $(TARGET_EXEC)

$(TARGET_EXEC): $(OBJFILES)
	$(CC) $(OBJFILES) $(LDFLAGS) $(LIBS) -o $@

$(OBJFILES): | $(VERSION_FILE) platform

platform: $(VENDOR_PKG)
	$(MAKE) -C $(PLATFORM_DIR)

$(VENDOR_PKG):
	$(MAKE) -C $(VENDOR_DIR) $@

$(VERSION_FILE):
	$(NODES_DIR)/utils/scripts/generate_version.sh

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< \
	    -o $@

clean:
	rm -f $(TARGET_EXEC) $(OBJFILES) $(OBJFILES:.o=.d)
	rm -f $(VERSION_FILE)

-include $(OBJFILES:.o=.d)
