# SPDX-License-Identifier: GPL-2.0-only
#
# Copyright (C) 2022-2023 ImmortalWrt.org

include $(TOPDIR)/rules.mk

LUCI_TITLE:=The modern ImmortalWrt proxy platform for ARM64/AMD64
LUCI_PKGARCH:=all
LUCI_DEPENDS:= \
	+sing-box \
	+firewall4 \
	+kmod-nft-tproxy \
	+ucode-mod-digest

PKG_NAME:=luci-app-homeproxy
# Vendored upstream snapshot fadaa676104f59ff6ace480a780a258d846d0aec.
PKG_VERSION:=2026.10.02
PKG_RELEASE:=2
override LUCI_LANGUAGES:=

define Build/Prepare/luci-app-homeproxy
	$(INSTALL_DIR) $(PKG_BUILD_DIR)/root/usr/lib/lua/luci/i18n
	po2lmo ./po/zh_Hans/homeproxy.po $(PKG_BUILD_DIR)/root/usr/lib/lua/luci/i18n/homeproxy-bundled.zh-cn.lmo
endef

define Package/luci-app-homeproxy/conffiles
/etc/config/homeproxy
/etc/homeproxy/certs/
/etc/homeproxy/ruleset/
/etc/homeproxy/resources/direct_list.txt
/etc/homeproxy/resources/proxy_list.txt
endef

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
