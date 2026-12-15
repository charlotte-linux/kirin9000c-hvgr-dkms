# SPDX-License-Identifier: GPL-2.0
# Out-of-tree Kbuild for HiSilicon Maleoon 910 (hvgr_v200 / p0000301)

HVGR_RELEASE_NAME ?= "B236"
HVGR_V200 := 1
CHIP_VER_DIR := hvgr_v200
HVGR_PLATFORM_NAME := p0000301
HVGR_PATH := $(src)/src
HVGR_ROOT := src

DEFINES := \
	-DHVGR_V200=200 \
	-DHVGR_V300=300 \
	-DHVGR_V350=350 \
	-DHVGR_VERSION_CODE=200 \
	-DHVGR_SUPPORT_SPEC_LOW=1 \
	-DHVGR_CMDQ_PROPERTY=0 \
	-DHVGR_RELEASE_NAME=\"$(HVGR_RELEASE_NAME)\" \
	-DHVGR_STATE_BUNDLE2=1 \
	-DHVGR_GPU_POWER_ASYNC

INCLUDE_DIR := \
	-I$(src)/compat \
	-I$(HVGR_PATH)/apicmd \
	-I$(HVGR_PATH)/apicmd/$(CHIP_VER_DIR) \
	-I$(HVGR_PATH)/apicmd/$(CHIP_VER_DIR)/apicmd \
	-I$(HVGR_PATH)/include \
	-I$(HVGR_PATH)/include/chip \
	-I$(HVGR_PATH)/include/chip/$(CHIP_VER_DIR) \
	-I$(HVGR_PATH)

SRC :=

include $(HVGR_PATH)/dm/Kbuild
include $(HVGR_PATH)/pm/Kbuild
include $(HVGR_PATH)/mem/Kbuild
include $(HVGR_PATH)/sch/Kbuild
include $(HVGR_PATH)/utils/Kbuild
include $(HVGR_PATH)/datan/Kbuild
include $(HVGR_PATH)/platform/Kbuild
include $(HVGR_PATH)/external/Kbuild

ccflags-y += $(INCLUDE_DIR) $(DEFINES) \
	-include $(src)/compat/hvgr_compat_618.h \
	-Wno-unused-function \
	-Wno-unused-variable \
	-Wno-missing-prototypes \
	-Wno-missing-declarations \
	-Wno-format \
	-Wno-format-extra-args \
	-Wno-undef \
	-Wno-implicit-fallthrough

obj-m += hvgr_kmd.o
hvgr_kmd-y := $(SRC:.c=.o)
