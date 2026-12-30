# SPDX-License-Identifier: GPL-2.0-only

# Load the uImage at 0x42800000 to enter its handoff code in place. The
# zImage then decompresses at 0x40008000 and the kernel maps both DDR halves.
define Build/e2631-ram-uimage
	$(TARGET_CC) -march=armv7-a -marm -c $(CURDIR)/e2631-ram-handoff.S -o $@.handoff.o
	$(TARGET_CROSS)objcopy -j .text -O binary $@.handoff.o $@.handoff
	cat $@.handoff $@ > $@.payload
	$(if $(UIMAGE_TIME),SOURCE_DATE_EPOCH="$(UIMAGE_TIME)") \
	mkimage -A $(LINUX_KARCH) -O linux -T kernel -C none \
		-a 0x42800040 -e 0x42800040 \
		-n '$(call toupper,$(LINUX_KARCH)) $(VERSION_DIST) Linux-$(LINUX_VERSION)' \
		-d $@.payload $@
	rm -f $@.handoff.o $@.handoff $@.payload
endef

define Build/e2631-expanded-slot-tar
	sh $(TOPDIR)/scripts/sysupgrade-tar.sh \
		--board zte_zxhn-e2631-27m --kernel $(IMAGE_KERNEL) --rootfs $(IMAGE_ROOTFS) $@
endef

define Build/e2631-slot26-kernel
	cat $(KDIR)/$(KERNEL_NAME) $(KDIR)/image-zx279128s-zte-zxhn-e2631-slot26.dtb > $@
endef

define Build/e2631-slot26-tar
	test "$$(stat -c%s $(IMAGE_ROOTFS))" -le $$((22 * 1024 * 1024 - 2 * 128 * 1024))
	mv $@ $@.kernel
	sh $(TOPDIR)/scripts/sysupgrade-tar.sh \
		--board zte_zxhn-e2631-26m --kernel $@.kernel --rootfs $(IMAGE_ROOTFS) $@ && \
		rm -f $@.kernel
endef

define Device/zte_zxhn-e2631
  DEVICE_MODEL := ZXHN E2631
  DEVICE_DTS := zx279128s-zte-zxhn-e2631-slot zx279128s-zte-zxhn-e2631 \
	zx279128s-zte-zxhn-e2631-slot26
  KERNEL_INITRAMFS := kernel-bin | append-e2631-ram-dtb | e2631-ram-uimage
  SUPPORTED_DEVICES := zte,zxhn-e2631
  DEVICE_PACKAGES := kmod-mt7915e kmod-mt7916-firmware wireless-regdb \
	kmod-nft-offload ubi-utils block-mount e2631-fwslot \
	luci-light luci-i18n-base-zh-cn luci-i18n-firewall-zh-cn \
	luci-theme-design luci-app-e2631-stock luci-i18n-e2631-stock-zh-cn libustream-mbedtls \
	zmeshd luci-app-zmesh zmesh-agent
  IMAGES := sysupgrade.tar sysupgrade-27m.tar
  IMAGE/sysupgrade.tar := e2631-slot26-kernel | uImage none -n E2631-slot26 | \
	check-size 4194272 | e2631-slot26-tar | append-metadata
  IMAGE/sysupgrade-27m.tar := e2631-expanded-slot-tar | append-metadata
endef
TARGET_DEVICES += zte_zxhn-e2631
