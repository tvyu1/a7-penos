TOOLCHAIN ?= /root/openfalcon_build/build/r3-toolchain/bin/arm-linux-
SYSROOT   ?= /root/openfalcon_build/build/r3-sysroot
DEPS_INC  ?= /root/openfalcon_build/build/r3-deps/include
CC        := $(TOOLCHAIN)gcc
AR        := $(TOOLCHAIN)ar
STRIP     := $(TOOLCHAIN)strip
HOST_CC   ?= gcc

BUILD_DIR := build/arm
HOST_DIR  := build/host
OUT_BIN   := $(BUILD_DIR)/a7-shell
BOOT_KEY_BIN := $(BUILD_DIR)/a7-boot-key
LVGL_LIB  := $(BUILD_DIR)/liblvgl.a

CFLAGS_COMMON := -std=c11 -O2 -Wall -Wextra -Wshadow -I. -Isrc -Ithird_party
CFLAGS_ARM    := $(CFLAGS_COMMON) -march=armv7-a -mfpu=neon-vfpv4 -mfloat-abi=hard \
                 --sysroot=$(SYSROOT) -I$(DEPS_INC) -I$(DEPS_INC)/libdrm \
                 -DLV_CONF_INCLUDE_SIMPLE -D_GNU_SOURCE
LDFLAGS_ARM   := --sysroot=$(SYSROOT) -L$(SYSROOT)/usr/lib -ldrm -lpthread -lm

LVGL_SRCS := $(shell find third_party/lvgl/src -name '*.c' ! -path '*/thorvg/*' 2>/dev/null)
LVGL_OBJS := $(patsubst third_party/lvgl/src/%.c,$(BUILD_DIR)/lvgl/%.o,$(LVGL_SRCS))

APP_SRCS  := $(wildcard src/*.c src/ui/*.c src/fonts/*.c)
APP_OBJS  := $(patsubst src/%.c,$(BUILD_DIR)/app/%.o,$(APP_SRCS))

TEST_SRCS := tests/test_core.c src/hal_rotate.c src/sys_hw_parse.c src/sys_wifi_parse.c

.PHONY: all clean test strip

all: $(OUT_BIN) $(BOOT_KEY_BIN)

$(BUILD_DIR)/lvgl/%.o: third_party/lvgl/src/%.c lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -Wno-unused-parameter -Wno-shadow -c $< -o $@

$(LVGL_LIB): $(LVGL_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILD_DIR)/app/%.o: src/%.c lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c $< -o $@

$(OUT_BIN): $(LVGL_LIB) $(APP_OBJS)
	$(CC) $(APP_OBJS) $(LVGL_LIB) $(LDFLAGS_ARM) -o $@

$(BOOT_KEY_BIN): tools/a7_boot_key.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) tools/a7_boot_key.c --sysroot=$(SYSROOT) -o $@

strip: $(OUT_BIN) $(BOOT_KEY_BIN)
	$(STRIP) --strip-unneeded $(OUT_BIN) $(BOOT_KEY_BIN)
	ls -lh $(OUT_BIN) $(BOOT_KEY_BIN)

test:
	@mkdir -p $(HOST_DIR)
	$(HOST_CC) $(CFLAGS_COMMON) -g -O1 -D_GNU_SOURCE $(TEST_SRCS) -o $(HOST_DIR)/test_core -lm
	$(HOST_DIR)/test_core

clean:
	rm -rf build
