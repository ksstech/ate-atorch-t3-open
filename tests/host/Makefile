# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
CC      ?= cc
PYTHON  ?= python3

OUT_DIR  = ../../build/host
SHIP_INC = $(OUT_DIR)/scpi_inc

BASE_CPPFLAGS = -I$(SHIP_INC) -DscpiCHAN_MAX=1 \
                -DscpiLINE_MAX=256 -DscpiREPLY_MAX=256 \
                -DLFS_NAME_MAX=63 -DLFS_NO_MALLOC -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR \
                -DhelpMAX_TOPICS=16 -DhelpMAX_OVERRIDE=4 -DhelpBLOCK_TEXT=512 -DhelpBLOCK_RUNS=24 -DHELP_NO_MALLOC \
                -I../../third_party/scpi/include \
                -I../../vendor/littlefs \
                -I../../vendor/help \
                -I../../firmware/core \
                -I../../firmware/proto \
                -I../../firmware/transport \
                -I../../firmware/ui
BASE_CFLAGS   = -std=c99 -O2 -Wall -Wextra -Werror
ASAN_FLAGS    = -fsanitize=address,undefined -fno-omit-frame-pointer

override CPPFLAGS := $(BASE_CPPFLAGS) $(CPPFLAGS)
override CFLAGS   := $(BASE_CFLAGS) $(CFLAGS)
override LDFLAGS  := $(LDFLAGS) -lm

SCPI_SRCS = \
	../../third_party/scpi/scpi.c \
	../../third_party/scpi/scpi_ieee.c \
	../../third_party/scpi/scpi_line.c \
	../../vendor/littlefs/lfs.c \
	../../vendor/littlefs/lfs_util.c \
	../../vendor/help/help.c \
	../../firmware/core/t3_i2c_diag.c \
	../../firmware/core/t3_mem_diag.c \
	../../firmware/core/t3_time.c \
	../../firmware/core/t3_evlog.c \
	../../firmware/core/t3_vib.c \
	../../firmware/core/t3_mic.c \
	../../firmware/core/t3_fft.c \
	../../firmware/core/t3_audio_cap.c \
	../../firmware/core/t3_att.c \
	../../firmware/core/t3_nvcal.c \
	../../firmware/core/t3_fs.c \
	../../firmware/core/t3_help.c \
	../../firmware/core/t3_ota.c \
	../../firmware/core/t3_ble_acl.c \
	../../firmware/core/t3_popup.c \
	../../firmware/proto/t3_scpi.c \
	../../firmware/transport/t3_rx_ring.c \
	../../firmware/ui/t3_gfx_strip.c

.PHONY: all test test-c test-asan test-py test-all clean

all: $(OUT_DIR)/test_scpi $(OUT_DIR)/scpi_tcp_server

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

$(SHIP_INC)/scpi.h: ../../third_party/scpi/include/scpi.h ../../scripts/patch_scpi_h.py | $(OUT_DIR)
	$(PYTHON) ../../scripts/patch_scpi_h.py $< $@

$(OUT_DIR)/test_scpi: test_scpi.c $(SCPI_SRCS) $(SHIP_INC)/scpi.h | $(OUT_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test_scpi.c $(SCPI_SRCS) $(LDFLAGS)

$(OUT_DIR)/test_scpi_asan: test_scpi.c $(SCPI_SRCS) $(SHIP_INC)/scpi.h | $(OUT_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ASAN_FLAGS) -o $@ test_scpi.c $(SCPI_SRCS) $(ASAN_FLAGS) $(LDFLAGS)

$(OUT_DIR)/scpi_tcp_server: scpi_tcp_server.c $(SCPI_SRCS) $(SHIP_INC)/scpi.h | $(OUT_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ scpi_tcp_server.c $(SCPI_SRCS) $(LDFLAGS)

$(OUT_DIR)/test_model_xt369p: test_model_xt369p.c $(SCPI_SRCS) $(SHIP_INC)/scpi.h | $(OUT_DIR)
	$(CC) $(CPPFLAGS) -DT3_MODEL_XT369P=1 $(CFLAGS) -o $@ test_model_xt369p.c $(SCPI_SRCS) $(LDFLAGS)

# Only its --verify-t3o1 mode is used (test_ota.py)
$(OUT_DIR)/test_scpi_xt369p: test_scpi.c $(SCPI_SRCS) $(SHIP_INC)/scpi.h | $(OUT_DIR)
	$(CC) $(CPPFLAGS) -DT3_MODEL_XT369P=1 $(CFLAGS) -o $@ test_scpi.c $(SCPI_SRCS) $(LDFLAGS)

test-c: $(OUT_DIR)/test_scpi $(OUT_DIR)/test_scpi_xt369p $(OUT_DIR)/test_model_xt369p
	$(OUT_DIR)/test_scpi
	$(OUT_DIR)/test_model_xt369p

test-asan: $(OUT_DIR)/test_scpi_asan
	$(OUT_DIR)/test_scpi_asan

test-py:
	$(PYTHON) -I test_gateway.py
	$(PYTHON) -I test_uboot_scripts.py
	$(PYTHON) -I test_ota.py
	$(PYTHON) -I test_cal_race.py
	$(PYTHON) -I test_web_console.py

test: test-c test-py

test-all: test-c test-asan test-py

clean:
	rm -rf $(OUT_DIR)
