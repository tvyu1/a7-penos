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
DOCTOR_BIN   := $(BUILD_DIR)/a7-doctor
OCR_BIN      := $(BUILD_DIR)/a7-ocr
ASR_BIN      := $(BUILD_DIR)/a7-asr
AI_BIN       := $(BUILD_DIR)/a7-ai
DEMO_BIN     := $(BUILD_DIR)/demo-scan-voice
STUDY_BIN    := $(BUILD_DIR)/a7-study
AI_CLIENT_BIN := $(BUILD_DIR)/a7-ai-client
NOTES_BIN    := $(BUILD_DIR)/a7-notes
CALC_BIN     := $(BUILD_DIR)/a7-calc
CLOCK_BIN    := $(BUILD_DIR)/a7-clock
READER_BIN   := $(BUILD_DIR)/a7-reader
VOCAB_BIN    := $(BUILD_DIR)/a7-vocab
RECORDER_BIN := $(BUILD_DIR)/a7-recorder
TERM_BIN     := $(BUILD_DIR)/a7-term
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

MD4C_SRCS      := third_party/md4c/md4c.c
MD4C_OBJS      := $(patsubst third_party/md4c/%.c,$(BUILD_DIR)/third_party/md4c/%.o,$(MD4C_SRCS))
TEXPRINTF_SRCS := third_party/libtexprintf/boxes.c \
                  third_party/libtexprintf/drawbox.c \
                  third_party/libtexprintf/error.c \
                  third_party/libtexprintf/lexer.c \
                  third_party/libtexprintf/parser.c \
                  third_party/libtexprintf/stringutils.c \
                  third_party/libtexprintf/texprintf.c
TEXPRINTF_OBJS := $(patsubst third_party/libtexprintf/%.c,$(BUILD_DIR)/third_party/libtexprintf/%.o,$(TEXPRINTF_SRCS))

# Standalone HAL & Algorithm SDK (liba7hal.a)
HAL_C_SRCS   := src/hal_scanner.c src/hal_audio.c src/sys_prefs.c \
                src/ocr_parse.c src/hal_ocr.c src/scan_math.c \
                src/scan_stitch.c src/scan_tenline.c src/scan_session.c \
                src/asr_parse.c src/asr_youdao_ws.c src/hal_asr.c \
                src/ai_parse.c src/hal_ai.c \
                src/ai_math_render.c src/ai_session_store.c \
                src/calc_eval.c src/notes_store.c src/dict_local.c src/srs_sm2.c \
                src/ime_pinyin.c src/sys_clipboard.c src/sys_notify.c \
                src/a7_ipc_client.c src/sys_ipc_parse.c
HAL_CXX_SRCS := src/ocr_stitch_bridge.cpp
HAL_OBJS     := $(patsubst src/%.c,$(BUILD_DIR)/app/%.o,$(HAL_C_SRCS)) \
                $(patsubst src/%.cpp,$(BUILD_DIR)/app/%.o,$(HAL_CXX_SRCS)) \
                $(TEXPRINTF_OBJS)

# Standalone App UI Shell SDK (liba7app.a)
APP_SDK_SRCS := src/a7_app_runtime.c src/a7_app_shade.c src/hal_display.c src/hal_rotate.c \
                src/hal_input.c src/hal_gesture.c src/sys_log.c src/sys_hw_parse.c \
                src/ai_md_lvgl.c \
                src/ui/ui_anim.c src/ui/ui_toast.c src/ui/ui_back_ind.c \
                src/ui/ui_control_center.c src/ui/ui_perf_overlay.c src/ui/ui_kbd.c \
                src/fonts/font_cn_14.c src/fonts/font_cn_18.c src/fonts/font_cn_full_18.c \
                src/fonts/font_ft_fallback.c
APP_SDK_OBJS := $(patsubst src/%.c,$(BUILD_DIR)/app/%.o,$(APP_SDK_SRCS)) $(MD4C_OBJS)

# Core Desktop Shell (a7-shell: pure C, lean RSS, zero libstdc++ dependency)
SHELL_EXCLUDE := src/a7_app_runtime.c src/a7_app_shade.c src/a7_ipc_client.c \
                 src/ocr_parse.c src/hal_ocr.c src/scan_math.c \
                 src/scan_stitch.c src/scan_tenline.c src/scan_session.c \
                 src/asr_parse.c src/asr_youdao_ws.c src/hal_asr.c \
                 src/ai_parse.c src/hal_ai.c \
                 src/ai_math_render.c src/ai_session_store.c src/ai_md_lvgl.c \
                 src/calc_eval.c src/notes_store.c src/dict_local.c src/srs_sm2.c \
                 src/fonts/font_cn_full_18.c
SHELL_SRCS    := $(filter-out $(SHELL_EXCLUDE),$(wildcard src/*.c src/ui/*.c src/fonts/*.c))
SHELL_OBJS    := $(patsubst src/%.c,$(BUILD_DIR)/app/%.o,$(SHELL_SRCS))

TEST_SRCS := tests/test_core.c src/hal_rotate.c src/hal_gesture.c src/hal_scanner.c \
             src/hal_audio.c src/sys_hw_parse.c src/sys_wifi_parse.c src/sys_prefs.c \
             src/sys_ipc_parse.c src/sys_files.c src/ocr_parse.c src/asr_parse.c \
             src/ai_parse.c src/ai_math_render.c src/ai_session_store.c \
             src/calc_eval.c src/notes_store.c src/dict_local.c src/srs_sm2.c \
             src/ime_pinyin.c src/sys_clipboard.c src/sys_notify.c \
             src/scan_math.c src/scan_stitch.c src/scan_tenline.c src/scan_session.c

FUZZ_SRCS := tests/test_fuzz.c src/hal_rotate.c src/hal_gesture.c src/hal_scanner.c \
             src/hal_audio.c src/sys_hw_parse.c src/sys_wifi_parse.c src/sys_prefs.c \
             src/sys_ipc_parse.c src/sys_files.c src/ocr_parse.c src/asr_parse.c \
             src/ai_parse.c src/calc_eval.c src/notes_store.c src/dict_local.c src/srs_sm2.c \
             src/ime_pinyin.c src/sys_clipboard.c src/sys_notify.c \
             src/scan_math.c src/scan_stitch.c src/scan_tenline.c

.PHONY: all clean test asan-test fuzz-test strip preview

all: $(OUT_BIN) $(BOOT_KEY_BIN) $(CTL_BIN) $(DOCTOR_BIN) $(OCR_BIN) $(ASR_BIN) $(AI_BIN) $(HAL_LIB) $(APP_LIB) $(DEMO_BIN) $(STUDY_BIN) $(AI_CLIENT_BIN) $(NOTES_BIN) $(CALC_BIN) $(CLOCK_BIN) $(READER_BIN) $(VOCAB_BIN) $(RECORDER_BIN) $(TERM_BIN)

$(BUILD_DIR)/lvgl/%.o: third_party/lvgl/src/%.c lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -Wno-unused-parameter -Wno-shadow -c $< -o $@

$(BUILD_DIR)/third_party/md4c/%.o: third_party/md4c/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -Wno-extra -Wno-shadow -Wno-unused-parameter -c $< -o $@

$(BUILD_DIR)/third_party/libtexprintf/%.o: third_party/libtexprintf/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -D_CTYPE_H=1 '-Disspace(c)=({int _c=(unsigned char)(c);_c==0x20||(_c>=0x09&&_c<=0x0D);})' -Wno-extra -Wno-shadow -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-maybe-uninitialized -Wno-stringop-overflow -c $< -o $@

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

$(DOCTOR_BIN): tools/a7_doctor.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) tools/a7_doctor.c --sysroot=$(SYSROOT) -o $@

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

$(STUDY_BIN): apps/a7_study/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_study/main.c -o $(BUILD_DIR)/app/a7_study.o
	$(CXX) $(BUILD_DIR)/app/a7_study.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -Wl,-rpath,/userdisk/a7os/lib -ldl -o $@

$(AI_CLIENT_BIN): apps/a7_ai_client/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_ai_client/main.c -o $(BUILD_DIR)/app/a7_ai_client.o
	$(CXX) $(BUILD_DIR)/app/a7_ai_client.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -Wl,-rpath,/userdisk/a7os/lib -ldl -o $@

$(NOTES_BIN): apps/a7_notes/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_notes/main.c -o $(BUILD_DIR)/app/a7_notes.o
	$(CXX) $(BUILD_DIR)/app/a7_notes.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -Wl,-rpath,/userdisk/a7os/lib -ldl -o $@

$(CALC_BIN): apps/a7_calc/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_calc/main.c -o $(BUILD_DIR)/app/a7_calc.o
	$(CXX) $(BUILD_DIR)/app/a7_calc.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -Wl,-rpath,/userdisk/a7os/lib -ldl -o $@

$(CLOCK_BIN): apps/a7_clock/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_clock/main.c -o $(BUILD_DIR)/app/a7_clock.o
	$(CC) $(BUILD_DIR)/app/a7_clock.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -o $@

$(READER_BIN): apps/a7_reader/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_reader/main.c -o $(BUILD_DIR)/app/a7_reader.o
	$(CXX) $(BUILD_DIR)/app/a7_reader.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -Wl,-rpath,/userdisk/a7os/lib -ldl -o $@

$(VOCAB_BIN): apps/a7_vocab/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_vocab/main.c -o $(BUILD_DIR)/app/a7_vocab.o
	$(CC) $(BUILD_DIR)/app/a7_vocab.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -o $@

$(RECORDER_BIN): apps/a7_recorder/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_recorder/main.c -o $(BUILD_DIR)/app/a7_recorder.o
	$(CC) $(BUILD_DIR)/app/a7_recorder.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -o $@

$(TERM_BIN): apps/a7_term/main.c $(APP_LIB) $(HAL_LIB) $(LVGL_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ARM) -c apps/a7_term/main.c -o $(BUILD_DIR)/app/a7_term.o
	$(CC) $(BUILD_DIR)/app/a7_term.o $(APP_LIB) $(HAL_LIB) $(LVGL_LIB) $(LDFLAGS_ARM) -o $@

strip: all
	$(STRIP) --strip-unneeded $(OUT_BIN) $(BOOT_KEY_BIN) $(CTL_BIN) $(DOCTOR_BIN) $(OCR_BIN) $(ASR_BIN) $(AI_BIN) $(DEMO_BIN) $(STUDY_BIN) $(AI_CLIENT_BIN) $(NOTES_BIN) $(CALC_BIN) $(CLOCK_BIN) $(READER_BIN) $(VOCAB_BIN) $(RECORDER_BIN) $(TERM_BIN)
	ls -lh $(OUT_BIN) $(BOOT_KEY_BIN) $(CTL_BIN) $(DOCTOR_BIN) $(OCR_BIN) $(ASR_BIN) $(AI_BIN) $(DEMO_BIN) $(STUDY_BIN) $(AI_CLIENT_BIN) $(NOTES_BIN) $(CALC_BIN) $(CLOCK_BIN) $(READER_BIN) $(VOCAB_BIN) $(RECORDER_BIN) $(TERM_BIN) $(HAL_LIB) $(APP_LIB)

HOST_LVGL_OBJS      := $(patsubst third_party/lvgl/src/%.c,$(HOST_DIR)/lvgl/%.o,$(LVGL_SRCS))
HOST_LVGL_LIB       := $(HOST_DIR)/liblvgl_host.a
HOST_MD4C_OBJS      := $(patsubst third_party/md4c/%.c,$(HOST_DIR)/third_party/md4c/%.o,$(MD4C_SRCS))
HOST_TEXPRINTF_OBJS := $(patsubst third_party/libtexprintf/%.c,$(HOST_DIR)/third_party/libtexprintf/%.o,$(TEXPRINTF_SRCS))
HOST_TEXPRINTF_ASAN := $(patsubst third_party/libtexprintf/%.c,$(HOST_DIR)/third_party/libtexprintf_asan/%.o,$(TEXPRINTF_SRCS))
HOST_UI_CFLAGS      := $(CFLAGS_COMMON) -DLV_CONF_INCLUDE_SIMPLE -D_GNU_SOURCE
HOST_CORE_SRCS      := src/hal_scanner.c src/hal_audio.c src/sys_prefs.c src/sys_ipc_parse.c src/ocr_parse.c \
                       src/asr_parse.c src/ai_parse.c src/ai_math_render.c src/ai_session_store.c \
                       src/ai_md_lvgl.c src/calc_eval.c src/notes_store.c \
                       src/dict_local.c src/srs_sm2.c src/ime_pinyin.c src/sys_clipboard.c src/sys_notify.c \
                       src/scan_math.c src/scan_stitch.c src/scan_tenline.c \
                       src/scan_session.c src/ui/ui_kbd.c \
                       src/fonts/font_cn_14.c src/fonts/font_cn_18.c src/fonts/font_cn_full_18.c
HOST_CORE_OBJS      := $(patsubst src/%.c,$(HOST_DIR)/core/%.o,$(HOST_CORE_SRCS)) $(HOST_MD4C_OBJS) $(HOST_TEXPRINTF_OBJS)
PREVIEW_OUT         ?= build/host/preview

$(HOST_DIR)/lvgl/%.o: third_party/lvgl/src/%.c lv_conf.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_UI_CFLAGS) -Wno-unused-parameter -Wno-shadow -c $< -o $@

$(HOST_DIR)/third_party/md4c/%.o: third_party/md4c/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(CFLAGS_COMMON) -D_GNU_SOURCE -Wno-extra -Wno-shadow -Wno-unused-parameter -c $< -o $@

$(HOST_DIR)/third_party/libtexprintf/%.o: third_party/libtexprintf/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(CFLAGS_COMMON) -g -O1 -D_GNU_SOURCE -Wno-extra -Wno-shadow -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-maybe-uninitialized -Wno-stringop-overflow -c $< -o $@

$(HOST_DIR)/third_party/libtexprintf_asan/%.o: third_party/libtexprintf/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(CFLAGS_COMMON) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -D_GNU_SOURCE -Wno-extra -Wno-shadow -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-maybe-uninitialized -Wno-stringop-overflow -c $< -o $@

$(HOST_LVGL_LIB): $(HOST_LVGL_OBJS)
	@mkdir -p $(dir $@)
	ar rcs $@ $^

$(HOST_DIR)/core/%.o: src/%.c lv_conf.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_UI_CFLAGS) -c $< -o $@

$(HOST_DIR)/host_a7app_shim.o: tests/host_a7app_shim.c lv_conf.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_UI_CFLAGS) -c $< -o $@

$(HOST_DIR)/preview_shell: tests/host_shell_preview.c src/ui/ui_home.c src/ui/ui_settings.c src/ui/ui_lockscreen.c src/ui/ui_kbd.c src/ime_pinyin.c src/sys_clipboard.c src/sys_notify.c src/sys_prefs.c src/hal_scanner.c src/fonts/font_cn_14.c src/fonts/font_cn_18.c src/fonts/font_cn_full_18.c $(HOST_LVGL_LIB)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_UI_CFLAGS) tests/host_shell_preview.c src/ui/ui_home.c src/ui/ui_settings.c src/ui/ui_lockscreen.c src/ui/ui_kbd.c src/ime_pinyin.c src/sys_clipboard.c src/sys_notify.c src/sys_prefs.c src/hal_scanner.c src/fonts/font_cn_14.c src/fonts/font_cn_18.c src/fonts/font_cn_full_18.c $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_study: apps/a7_study/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_study/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_notes: apps/a7_notes/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_notes/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_calc: apps/a7_calc/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_calc/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_clock: apps/a7_clock/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_clock/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_reader: apps/a7_reader/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_reader/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_vocab: apps/a7_vocab/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_vocab/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_recorder: apps/a7_recorder/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_recorder/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

$(HOST_DIR)/preview_term: apps/a7_term/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB)
	$(HOST_CC) $(HOST_UI_CFLAGS) apps/a7_term/main.c $(HOST_DIR)/host_a7app_shim.o $(HOST_CORE_OBJS) $(HOST_LVGL_LIB) -lpthread -lm -ldl -o $@

preview: $(HOST_DIR)/preview_shell $(HOST_DIR)/preview_study $(HOST_DIR)/preview_notes $(HOST_DIR)/preview_calc $(HOST_DIR)/preview_clock $(HOST_DIR)/preview_reader $(HOST_DIR)/preview_vocab $(HOST_DIR)/preview_recorder $(HOST_DIR)/preview_term
	$(HOST_DIR)/preview_shell "$(PREVIEW_OUT)"
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_study.png" $(HOST_DIR)/preview_study
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_notes.png" $(HOST_DIR)/preview_notes
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_calc.png" $(HOST_DIR)/preview_calc
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_clock.png" $(HOST_DIR)/preview_clock
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_reader.png" $(HOST_DIR)/preview_reader
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_vocab.png" $(HOST_DIR)/preview_vocab
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_recorder.png" $(HOST_DIR)/preview_recorder
	A7_PREVIEW_OUT="$(PREVIEW_OUT)/preview_term.png" $(HOST_DIR)/preview_term

test: $(HOST_TEXPRINTF_OBJS)
	@mkdir -p $(HOST_DIR)
	$(HOST_CC) $(CFLAGS_COMMON) -g -O1 -D_GNU_SOURCE $(TEST_SRCS) $(HOST_TEXPRINTF_OBJS) -o $(HOST_DIR)/test_core -lpthread -lm -ldl
	$(HOST_DIR)/test_core

asan-test: $(HOST_TEXPRINTF_ASAN)
	@mkdir -p $(HOST_DIR)
	$(HOST_CC) $(CFLAGS_COMMON) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -D_GNU_SOURCE $(TEST_SRCS) $(HOST_TEXPRINTF_ASAN) -o $(HOST_DIR)/test_core_asan -lpthread -lm -ldl
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(HOST_DIR)/test_core_asan

fuzz-test:
	@mkdir -p $(HOST_DIR)
	$(HOST_CC) $(CFLAGS_COMMON) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -D_GNU_SOURCE $(FUZZ_SRCS) -o $(HOST_DIR)/test_fuzz_asan -lpthread -lm -ldl
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(HOST_DIR)/test_fuzz_asan

clean:
	rm -rf build

-include $(shell find $(BUILD_DIR)/app -name '*.d' 2>/dev/null)
