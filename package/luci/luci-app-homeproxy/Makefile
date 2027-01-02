# SPDX-License-Identifier: GPL-2.0-only
#
# Copyright (C) 2022-2023 ImmortalWrt.org

include $(TOPDIR)/rules.mk

LUCI_TITLE:=HomeProxy for the E2631
LUCI_PKGARCH:=all
LUCI_DEPENDS:= \
	@TARGET_zx279128 \
	+firewall4 \
	+kmod-nft-tproxy \
	+kmod-nft-socket \
	+kmod-inet-diag \
	+kmod-tun \
	+apk +ca-bundle +cgi-io +ip-full +rpcd-mod-file \
	+ucode-mod-digest

PKG_NAME:=luci-app-homeproxy
# Vendored upstream snapshot fadaa676104f59ff6ace480a780a258d846d0aec.
PKG_VERSION:=2026.10.02
PKG_RELEASE:=3
override LUCI_LANGUAGES:=

define Build/Prepare/luci-app-homeproxy
	$(INSTALL_DIR) $(PKG_BUILD_DIR)/root/usr/lib/lua/luci/i18n
	po2lmo ./po/zh_Hans/homeproxy.po $(PKG_BUILD_DIR)/root/usr/lib/lua/luci/i18n/homeproxy-bundled.zh-cn.lmo
	$(INSTALL_DIR) $(PKG_BUILD_DIR)/root/usr/bin
	ln -sf /mnt/userdata/sing-box/sing-box $(PKG_BUILD_DIR)/root/usr/bin/sing-box
	cd $(PKG_BUILD_DIR)/root && chmod 0755 etc/init.d/homeproxy \
		etc/homeproxy/scripts/*.sh etc/homeproxy/scripts/update_subscriptions.uc \
		usr/libexec/e2631-install-sing-box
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
