# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/image.mk

DTC_FLAGS := $(filter-out -Wno-graph_child_address,$(DTC_FLAGS))

define Build/append-e2631-ram-dtb
	cat $(KDIR)/image-zx279128s-zte-zxhn-e2631.dtb >> $@
endef

define Device/Default
  PROFILES := Default
  DEVICE_VENDOR := ZTE
  DEVICE_DTS_DIR := ../dts
  KERNEL_LOADADDR := 0x40008000
  KERNEL_ENTRY := 0x40008000
  KERNEL_NAME := zImage
  KERNEL_SIZE := 4096k
  KERNEL := kernel-bin | append-dtb | uImage none | check-size $$(KERNEL_SIZE)
  BLOCKSIZE := 128k
  PAGESIZE := 2048
  UBINIZE_OPTS := -E 5
  KERNEL_INITRAMFS := kernel-bin | append-dtb | uImage none
  KERNEL_INITRAMFS_SUFFIX := .uImage
endef

-include $(sort $(wildcard $(CURDIR)/boards/*.mk))

$(eval $(call BuildImage))
