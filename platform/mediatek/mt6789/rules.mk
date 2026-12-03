LOCAL_DIR := $(GET_LOCAL_DIR)

MODULE := $(LOCAL_DIR)

ARCH	:= arm64
ARM_CPU := cortex-a53
CPU     := generic
WITH_SMP ?= 0

GLOBAL_INCLUDES += \
	$(LOCAL_DIR)/$(SUB_PLATFORM)/include

# MODULE_SRCS += \
# 	$(LOCAL_DIR)/platform.c \
# 	$(LOCAL_DIR)/uart.c \
# 	$(LOCAL_DIR)/interrupts.c \
# 	$(LOCAL_DIR)/timer.c \
# 	$(LOCAL_DIR)/debug.c \
# 	$(LOCAL_DIR)/mt_gpt.c

MODULE_SRCS += \
    $(LOCAL_DIR)/platform.c \
    $(LOCAL_DIR)/uart.c \
    $(LOCAL_DIR)/interrupts.c \
    $(LOCAL_DIR)/timer.c \
    $(LOCAL_DIR)/debug.c \
    $(LOCAL_DIR)/mt_gpt.c \
    $(LOCAL_DIR)/mt_clock.c \
    $(LOCAL_DIR)/mt_msdc.c \
    $(LOCAL_DIR)/mt_dtb.c \
    $(LOCAL_DIR)/mt_boot.c \
    $(LOCAL_DIR)/mt_boot_entry.S \
    $(LOCAL_DIR)/mt_bootimg.c \
    $(LOCAL_DIR)/mt_gzip.c \
    $(LOCAL_DIR)/mt_ufs.c \
    $(LOCAL_DIR)/mt_linux.c \
    $(LOCAL_DIR)/mt_pstore.c \
    $(LOCAL_DIR)/breadcrumb.c \
    $(LOCAL_DIR)/kaiho_text.c

MODULE_DEPS += \
    lib/bio \
    lib/bcache \
    lib/partition \
    external/lib/fdt

WITH_KERNEL_VM := 1
WITH_LIB_HEAP := 1
WITH_LINKER_GC := 1

# T2.1: timer/GIC bring-up (SBC-safe, still RAM-only path until gated)
WITH_DEV_TIMER := 1
WITH_DEV_INTERRUPT := 1

GLOBAL_DEFINES += \
    WITH_SMP=0 \
    SMP_MAX_CPUS=1

# Debug
DEBUG := 1

include platform/mediatek/common/rules.mk

include make/module.mk
