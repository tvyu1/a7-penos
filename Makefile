TOOLCHAIN ?= /root/openfalcon_build/build/r3-toolchain/bin/arm-linux-
SYSROOT   ?= /root/openfalcon_build/build/r3-sysroot
DEPS_INC  ?= /root/openfalcon_build/build/r3-deps/include
CC        := $(TOOLCHAIN)gcc
CXX       := $(TOOLCHAIN)g++
AR        := $(TOOLCHAIN)ar
STRIP     := $(TOOLCHAIN)strip
HOST_CC   ?= gcc

BUILD_DIR    := build/arm
HOST_DIR     := build/host
OUT_BIN      := $(BUILD_DIR)/a7-shell
BOOT_KEY_BIN := $(BUILD_DIR)/a7-boot-key
CTL_BIN      := $(BUILD_DIR)/a7-ctl
OCR_BIN      := $(BUILD_DIR)/a7-ocr
ASR_BIN      := $(BUILD_DIR)/a7-asr
AI_BIN       := $(BUILD_DIR)/a7-ai
DEMO_BIN     := $(BUILD_DIR)/demo-scan-voice
HAL_LIB      := $(BUILD_DIR)/liba7hal.a
APP_LIB      := $(BUILD_DIR)/liba7app.a
LVGL_LIB     := $(BUILD_DIR)/liblvgl.a

CFLAGS_COMMON := -std=c11 -O2 -Wall -Wextra -Wshadow -I. -Iinclude -Isrc -Ithird_party
CFLAGS_ARM    := $(CFLAGS_COMMON) -MMD -MP -march=armv7-a -mfpu=neon-vfpv4 -mfloat-abi=hard \
                 --sysroot=$(SYSROOT) -I$(DEPS_INC) -I$(DEPS_INC)/libdrm \
                 -I/mnt/e/a7kaifa/bilinext/bilipen-y09/native/third_party/headers/freetype \
                 -DLV_CONF_INCLUDE_SIMPLE -D_GNU_SOURCE
CXXFLAGS_ARM  := -std=c++14 -O2 -Wall -Wextra -MMD -MP -I. -Iinclude -Isrc \
                 -march=armv7-a -mfpu=neon-vfpv4 -mfloat-abi=hard \
                 --sysroot=$(SYSROOT) -D_GNU_SOURCE
LDFLAGS_ARM   := --sysroot=$(SYSROOT) -L$(SYSROOT)/usr/lib -ldrm -lpthread -lm -ldl
LDFLAGS_SDK   := --sysroot=$(SYSROOT) -L$(SYSROOT)/usr/lib -Wl,-rpath,/userdisk/a7os/lib -lpthread -lm -ldl

LVGL_SRCS := $(shell find third_party/lvgl/src -name '*.c' ! -path '*/thorvg/*' 2>/dev/null)
LVGL_OBJS := $(patsubst third_party/lvgl/src/%.c,$(BUILD_DIR)/lvgl/%.o,$(LVGL_SRCS))

# Standalone HAL & Algorithm SDK (liba7hal.a)
HAL_C_SRCS   := src/hal_scanner.c src/hal_audio.c src/sys_prefs.c \
                src/ocr_parse.c src/hal_ocr.c src/scan_math.c \
                src/scan_stitch.c src/scan_tenline.c src/scan_session.c \
                src/asr_parse.c src/asr_youdao_ws.c src/hal_asr.c \
                src/ai_parse.c src/hal_ai.c \
                src/a7_ipc_client.c src/sys_ipc_parse.c
HAL_CXX_SRCS := src/ocr_stitch_bridge.cpp
HAL_OBJS     := $(patsubst src/%.c,$(BUILD_DIR)/app/%.o,$(HAL_C_SRCS)) \
                $(patsubst src/%.cpp,$(BUILD_DIR)/app/%.o,$(HAL_CXX_SRCS))

# Standalone App UI Shell SDK (liba7app.a)
APP_SDK_SRCS := src/a7_app_runtime.c src/a7_app_shade.c src/hal_display.c src/hal_rotate.c \
                src/hal_input.c src/hal_gesture.c src/sys_log.c src/sys_hw_parse.c \
                src/ui/ui_anim.c src/ui/ui_toast.c src/ui/ui_back_ind.c \
                src/ui/ui_control_center.c src/ui/ui_perf_overlay.c \
                src/fonts/font_cn_14.c src/fonts/font_cn_18.c src/fonts/font_cn_full_18.c \
                src/fonts/font_ft_fallback.c
APP_SDK_OBJS := $(patsubst src/%.c,$(BUILD_DIR)/app/%.o,$(APP_SDK_SRCS))

# Core Desktop Shell (a7-shell: pure C, lean RSS, zero libstdc++ dependency)
SHELL_EXCLUDE := src/a7_app_runtime.c src/a7_app_shade.c src/a7_ipc_client.c \
                 src/ocr_parse.c src/hal_ocr.c src/scan_math.c \
                 src/scan_stitch.c src/scan_tenline.c src/scan_session.c \
                 src/asr_parse.c src/asr_youdao_ws.c src/hal_asr.c \
                 src/ai_parse.c src/hal_ai.c \
                 src/fonts/font_cn_full_18.c
SHELL_SRCS    := $(filter-out $(SHELL_EXCLUDE),$(wildcard src/*.c src/ui/*.c src/fonts/*.c))
SHELL_OBJS    := $(patsubst src/%.c,$(BUILD_DIR)/app/%.o,$(SHELL_SRCS))

TEST_SRCS := tests/test_core.c src/hal_rotate.c src/hal_gesture.c src/hal_scanner.c \
             src/hal_audio.c src/sys_hw_parse.c src/sys_wifi_parse.c src/sys_prefs.c \
             src/sys_ipc_parse.c src/sys_files.c src/ocr_parse.c src/asr_parse.c \
             src/ai_parse.c src/scan_math.c src/scan_stitch.c src/scan_tenline.c src/scan_session.c

.PHONY: all clean test strip

all: $(OUT_BIN) $(BOOT_KEY_BIN) $(CTL_BIN) $(OCR_BIN) $(ASR_BIN) $(AI_BIN) $(HAL_LIB) $(APP_LIB) $(DEMO_BIN)

$(BUILD_DIR)/lvgl/%.o: third_party/lvgl/src/%.c lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -Wno-unused-parameter -Wno-shadow -c $< -o $@

$(LVGL_LIB): $(LVGL_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILD_DIR)/app/%.o: src/%.c lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c $< -o $@

$(BUILD_DIR)/app/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS_ARM) -c $< -o $@

$(HAL_LIB): $(HAL_OBJS)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $^

$(APP_LIB): $(APP_SDK_OBJS)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $^

$(OUT_BIN): $(LVGL_LIB) $(SHELL_OBJS)
	$(CC) $(SHELL_OBJS) $(LVGL_LIB) $(LDFLAGS_ARM) -o $@

$(BOOT_KEY_BIN): tools/a7_boot_key.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) tools/a7_boot_key.c --sysroot=$(SYSROOT) -o $@

$(CTL_BIN): tools/a7_ctl.c include/a7os/system.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) tools/a7_ctl.c --sysroot=$(SYSROOT) -o $@

$(OCR_BIN): tools/a7_ocr_cli.c $(HAL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c tools/a7_ocr_cli.c -o $(BUILD_DIR)/app/a7_ocr_cli.o
	$(CXX) $(BUILD_DIR)/app/a7_ocr_cli.o $(HAL_LIB) $(LDFLAGS_SDK) -o $@

$(ASR_BIN): tools/a7_asr_cli.c $(HAL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c tools/a7_asr_cli.c -o $(BUILD_DIR)/app/a7_asr_cli.o
	$(CXX) $(BUILD_DIR)/app/a7_asr_cli.o $(HAL_LIB) $(LDFLAGS_SDK) -o $@

$(AI_BIN): tools/a7_ai_cli.c $(HAL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c tools/a7_ai_cli.c -o $(BUILD_DIR)/app/a7_ai_cli.o
	$(CXX) $(BUILD_DIR)/app/a7_ai_cli.o $(HAL_LIB) $(LDFLAGS_SDK) -o $@

$(DEMO_BIN): apps/demo_scan_voice/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/demo_scan_voice/main.c -o $(BUILD_DIR)/app/demo_scan_voice.o
	$(CXX) $(BUILD_DIR)/app/demo_scan_voice.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -Wl,-rpath,/userdisk/a7os/lib -ldl -o $@

strip: all
	$(STRIP) --strip-unneeded $(OUT_BIN) $(BOOT_KEY_BIN) $(CTL_BIN) $(OCR_BIN) $(ASR_BIN) $(AI_BIN) $(DEMO_BIN)
	ls -lh $(OUT_BIN) $(BOOT_KEY_BIN) $(CTL_BIN) $(OCR_BIN) $(ASR_BIN) $(AI_BIN) $(DEMO_BIN) $(HAL_LIB) $(APP_LIB)

test:
	@mkdir -p $(HOST_DIR)
	$(HOST_CC) $(CFLAGS_COMMON) -g -O1 -D_GNU_SOURCE $(TEST_SRCS) -o $(HOST_DIR)/test_core -lm -ldl
	$(HOST_DIR)/test_core

clean:
	rm -rf build

-include $(shell find $(BUILD_DIR)/app -name '*.d' 2>/dev/null)
