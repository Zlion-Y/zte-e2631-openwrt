# SPDX-License-Identifier: GPL-2.0-only

define Device/zte_zxhn-e2631
  DEVICE_MODEL := ZXHN E2631
  DEVICE_DTS := zx279128s-zte-zxhn-e2631
  SUPPORTED_DEVICES := zte,zxhn-e2631
  DEVICE_PACKAGES := kmod-mt7915e kmod-mt7916-firmware wireless-regdb \
	kmod-nft-offload ubi-utils block-mount e2631-fwslot \
	luci luci-i18n-base-zh-cn luci-proto-ppp \
	luci-app-e2631 luci-app-e2631-wanport luci-i18n-e2631-wanport-zh-cn \
	luci-theme-argon luci-theme-bootstrap libustream-mbedtls \
	zmeshd luci-app-zmesh zmesh-agent zmesh-backhaul kmod-veth
  # This profile currently publishes only the RAM diagnostic image.
  IMAGES :=
endef
TARGET_DEVICES += zte_zxhn-e2631
