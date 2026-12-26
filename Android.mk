#
# Copyright (C) 2015 The CyanogenMod Project
# Copyright (C) 2026 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

A37_PATH := $(call my-dir)
LOCAL_PATH := $(A37_PATH)

ifeq ($(TARGET_DEVICE), A37)

include $(A37_PATH)/mainline/ril/Android.mk
include $(A37_PATH)/mainline/sensors/Android.mk
include $(A37_PATH)/rootdir/Android.mk
include $(A37_PATH)/wifi/Android.mk
LOCAL_PATH := $(A37_PATH)
include $(CLEAR_VARS)

FIRMWARE_MBA_IMAGES := \
    mba.mbn

FIRMWARE_MODEM_IMAGES := \
    modem.b00 modem.b01 modem.b02 modem.b03 modem.b04 modem.b05 \
    modem.b06 modem.b08 modem.b09 modem.b12 modem.b13 modem.b14 \
    modem.b15 modem.b16 modem.b17 modem.b18 modem.b21 modem.b22 \
    modem.b23 modem.b25 modem.b26 modem.mdt

FIRMWARE_WCNSS_IMAGES := \
    wcnss.b00 wcnss.b01 wcnss.b02 wcnss.b04 wcnss.b06 \
    wcnss.b09 wcnss.b10 wcnss.b11 wcnss.mdt

MAINLINE_FW_SYMLINKS := $(addprefix $(TARGET_OUT_VENDOR)/firmware/,$(FIRMWARE_MBA_IMAGES) $(FIRMWARE_MODEM_IMAGES) $(FIRMWARE_WCNSS_IMAGES))
$(MAINLINE_FW_SYMLINKS):
	@echo "Mainline firmware symlink: $@"
	@mkdir -p $(dir $@)
	$(hide) ln -sf /vendor/firmware_mnt/image/$(notdir $@) $@

MAINLINE_FW_MNT := $(TARGET_OUT_VENDOR)/firmware_mnt
$(MAINLINE_FW_MNT):
	@echo "Mainline firmware_mnt dir: $@"
	@mkdir -p $@

ALL_DEFAULT_INSTALLED_MODULES += $(MAINLINE_FW_SYMLINKS) $(MAINLINE_FW_MNT)

endif
