# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk

ARCH:=arm
BOARD:=zx279128
BOARDNAME:=ZTE ZX279128
FEATURES:=squashfs nand pci pcie ramdisk
CPU_TYPE:=cortex-a9
SUBTARGETS:=generic

KERNEL_PATCHVER:=7.3

KERNELNAME:=zImage dtbs

SCAN_DEPS = image/boards/*.mk

include $(INCLUDE_DIR)/target.mk

DEFAULT_PACKAGES += \
	kmod-leds-gpio kmod-gpio-button-hotplug \
	wpad-mbedtls

$(eval $(call BuildTarget))
