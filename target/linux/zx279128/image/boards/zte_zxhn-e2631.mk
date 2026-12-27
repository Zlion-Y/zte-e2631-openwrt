# SPDX-License-Identifier: GPL-2.0-only

define Device/zte_zxhn-e2631
  DEVICE_MODEL := ZXHN E2631
  DEVICE_DTS := zx279128s-zte-zxhn-e2631-slot zx279128s-zte-zxhn-e2631
  KERNEL_INITRAMFS := kernel-bin | append-e2631-ram-dtb | uImage-ramboot
  SUPPORTED_DEVICES := zte,zxhn-e2631
  DEVICE_PACKAGES := kmod-mt7915e kmod-mt7916-firmware wireless-regdb \
	kmod-nft-offload ubi-utils block-mount xz-utils tar e2631-fwslot \
	luci-light luci-i18n-base-zh-cn luci-i18n-firewall-zh-cn \
	luci-theme-design luci-app-e2631-stock luci-i18n-e2631-stock-zh-cn libustream-mbedtls \
	zmeshd luci-app-zmesh zmesh-agent
  IMAGES := sysupgrade.tar
  IMAGE/sysupgrade.tar := sysupgrade-tar | append-metadata
endef
TARGET_DEVICES += zte_zxhn-e2631
