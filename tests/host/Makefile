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
                -DGRAPH_VIEW_NO_RING -DGRAPH_CASCADE_CFG_I32=0 -DGRAPH_CASCADE_CFG_AVG=0 \
                -I../../third_party/scpi/include \
                -I../../vendor/littlefs \
                -I../../vendor/help \
                -I../../vendor/graphing \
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
	../../vendor/graphing/graph_cascade.c \
	../../vendor/graphing/graph_view.c \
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
	../../firmware/ui/t3_gfx_strip.c \
	../../firmware/ui/t3_ui_style.c \
	../../firmware/ui/t3_font_smooth.c

# Draws every page in every theme and font with the real UI code (needs no hardware)
UI_SRCS = $(filter-out ../../third_party/% %/t3_scpi.c %/t3_rx_ring.c,$(SCPI_SRCS))

.PHONY: all test test-c test-asan test-py test-ui test-all clean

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

test-c: $(OUT_DIR)/test_scpi
	$(OUT_DIR)/test_scpi

test-asan: $(OUT_DIR)/test_scpi_asan
	$(OUT_DIR)/test_scpi_asan

test-py:
	$(PYTHON) -I test_gateway.py
	$(PYTHON) -I test_uboot_scripts.py
	$(PYTHON) -I test_ota.py
	$(PYTHON) -I test_cal_race.py
	$(PYTHON) -I test_web_console.py

$(OUT_DIR)/ui_render: ui_render.c ../../firmware/ui/t3_ui_minimal.c $(UI_SRCS) $(SHIP_INC)/scpi.h | $(OUT_DIR)
	$(CC) -Iui_stub -I../../vendor/open-atorch-t3/include $(CPPFLAGS) $(CFLAGS) -std=gnu99 -Wno-format-truncation \
		$(ASAN_FLAGS) -o $@ ui_render.c $(UI_SRCS) $(ASAN_FLAGS) $(LDFLAGS)

# Pictures end up in $(OUT_DIR)/ui/<theme>_<font>_<page>.ppm
test-ui: $(OUT_DIR)/ui_render
	mkdir -p $(OUT_DIR)/ui
	$(OUT_DIR)/ui_render $(OUT_DIR)/ui

test: test-c test-py

test-all: test-c test-asan test-py test-ui

clean:
	rm -rf $(OUT_DIR)
