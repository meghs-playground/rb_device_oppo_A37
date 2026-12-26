#
# Copyright (C) 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

A37_DTB := $(TARGET_OUT_INTERMEDIATES)/DTB_OBJ/arch/$(TARGET_ARCH)/boot/dts/qcom/msm8916-oppo-a37.dtb
LK2ND_IMG := device/oppo/A37/prebuilt/lk2nd-msm8916.img
LK2ND_OFFSET := 524288

A37_BOOT_ARGS = $(patsubst $(INSTALLED_DTBIMAGE_TARGET),$(A37_DTB),$(INTERNAL_BOOTIMAGE_ARGS))
A37_RECOVERY_ARGS = $(patsubst $(INSTALLED_DTBIMAGE_TARGET),$(A37_DTB),$(INTERNAL_RECOVERYIMAGE_ARGS))

# Prepend 512 KiB-padded lk2nd image ahead of the standard Android boot/recovery image.
define a37-wrap-lk2nd
python3 -c 'import sys; lk=open(sys.argv[1],"rb").read(); raw=open(sys.argv[2],"rb").read(); off=int(sys.argv[4]); assert len(lk)<=off; open(sys.argv[3],"wb").write(lk.ljust(off,b"\0")+raw)' "$(LK2ND_IMG)" "$(1).raw" "$(1)" "$(LK2ND_OFFSET)" && rm -f "$(1).raw"
endef

# Ensure modules_install runs before system.img is packed even when vendor is inside system
$(INSTALLED_SYSTEMIMAGE_TARGET): $(TARGET_PREBUILT_INT_KERNEL)

$(INSTALLED_BOOTIMAGE_TARGET): $(MKBOOTIMG) $(INTERNAL_BOOTIMAGE_FILES) $(INSTALLED_DTBIMAGE_TARGET) $(BOOTIMAGE_EXTRA_DEPS) $(LK2ND_IMG)
	$(call pretty,"Target lk2nd-wrapped boot image: $@")
	$(hide) test -f "$(A37_DTB)" || { echo "Missing $(A37_DTB)"; exit 1; }
	$(hide) $(MKBOOTIMG) $(A37_BOOT_ARGS) $(INTERNAL_MKBOOTIMG_VERSION_ARGS) $(BOARD_MKBOOTIMG_ARGS) --output $@.raw
	$(hide) $(call a37-wrap-lk2nd,$@)
	$(hide) $(call assert-max-image-size,$@,$(BOARD_BOOTIMAGE_PARTITION_SIZE))

.PHONY: bootimage-nodeps
bootimage-nodeps: $(MKBOOTIMG) $(LK2ND_IMG)
	@echo "make $@: ignoring dependencies"
	$(hide) $(MKBOOTIMG) $(A37_BOOT_ARGS) $(INTERNAL_MKBOOTIMG_VERSION_ARGS) $(BOARD_MKBOOTIMG_ARGS) --output $(INSTALLED_BOOTIMAGE_TARGET).raw
	$(hide) $(call a37-wrap-lk2nd,$(INSTALLED_BOOTIMAGE_TARGET))
	$(hide) $(call assert-max-image-size,$(INSTALLED_BOOTIMAGE_TARGET),$(BOARD_BOOTIMAGE_PARTITION_SIZE))

$(INSTALLED_RECOVERYIMAGE_TARGET): $(MKBOOTIMG) $(recovery_ramdisk) $(recovery_kernel) $(INSTALLED_DTBIMAGE_TARGET) $(RECOVERYIMAGE_EXTRA_DEPS) $(LK2ND_IMG)
	$(call pretty,"Target lk2nd-wrapped recovery image: $@")
	$(hide) test -f "$(A37_DTB)" || { echo "Missing $(A37_DTB)"; exit 1; }
	$(hide) $(MKBOOTIMG) $(A37_RECOVERY_ARGS) $(INTERNAL_MKBOOTIMG_VERSION_ARGS) $(BOARD_MKBOOTIMG_ARGS) --output $@.raw --id > $(RECOVERYIMAGE_ID_FILE)
	$(hide) $(call a37-wrap-lk2nd,$@)
	$(hide) $(call assert-max-image-size,$@,$(BOARD_RECOVERYIMAGE_PARTITION_SIZE))
