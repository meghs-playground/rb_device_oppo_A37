# SPDX-License-Identifier: Apache-2.0

LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)

LOCAL_MODULE := libmainline-ril
LOCAL_PROPRIETARY_MODULE := true
LOCAL_SRC_FILES := \
    reference-ril.c \
    atchannel.c \
    at_tok.c \
    misc.c \
    qmi_wwan_data.c

LOCAL_STATIC_LIBRARIES := \
    libqemu_pipe \
    libbase

LOCAL_SHARED_LIBRARIES := \
    libcutils \
    liblog \
    libqrtr \
    libril \
    librilutils \
    libutils

LOCAL_CFLAGS := \
    -DRIL_SHLIB \
    -Wno-unused-parameter \
    -Wno-unused-variable \
    -Wno-unused-function \
    -Wno-error

LOCAL_C_INCLUDES += \
    hardware/ril/include \
    hardware/ril/include/telephony \
    device/oppo/A37/mainline/qcom/qrtr/include \
    device/oppo/A37/mainline/qcom/qrtr/lib

include $(BUILD_SHARED_LIBRARY)
