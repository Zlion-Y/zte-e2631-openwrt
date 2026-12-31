include $(TOPDIR)/rules.mk

PKG_NAME:=e2631-fwslot
PKG_RELEASE:=3

PKG_LICENSE:=GPL-2.0-only
PKG_MAINTAINER:=Zlion-Y

SLOT26_HEADER:=$(TOPDIR)/target/linux/zx279128/files/include/linux/mtd/e2631-slot26.h
PKG_FILE_DEPENDS:=$(SLOT26_HEADER)

include $(INCLUDE_DIR)/package.mk

define Package/e2631-fwslot
  SECTION:=firmware
  CATEGORY:=Firmware
  TITLE:=Flash and select the ZTE ZXHN E2631 firmware slots
endef

define Package/e2631-fwslot/description
  Installs native sysupgrade images in the running ZWRT firmware slot and
  verifies the intact fallback before writing. "info" reports both slots.
  Includes NAND auditing and userdata block qualification.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
	$(CP) $(SLOT26_HEADER) $(PKG_BUILD_DIR)/
endef

define Build/Compile
	# Keep slot maintenance and read-only diagnostics usable in the upgrade RAMFS.
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -static -Wall -Werror \
		-o $(PKG_BUILD_DIR)/e2631-fwslot $(PKG_BUILD_DIR)/e2631-fwslot.c
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -static -Wall -Werror \
		-o $(PKG_BUILD_DIR)/e2631-nand-audit $(PKG_BUILD_DIR)/e2631-nand-audit.c
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -Wall -Werror \
		-o $(PKG_BUILD_DIR)/e2631-userdata-qualify $(PKG_BUILD_DIR)/e2631-userdata-qualify.c
endef

define Package/e2631-fwslot/install
	$(INSTALL_DIR) $(1)/etc/sysctl.d
	$(INSTALL_DATA) ./files/90-e2631-conntrack.conf $(1)/etc/sysctl.d/
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/e2631-fwslot $(1)/usr/sbin/e2631-fwslot
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/e2631-nand-audit $(1)/usr/sbin/e2631-nand-audit
	$(INSTALL_DIR) $(1)/usr/libexec
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/e2631-userdata-qualify $(1)/usr/libexec/e2631-userdata-qualify
	$(INSTALL_DIR) $(1)/lib/upgrade/platform.d
endef

$(eval $(call BuildPackage,e2631-fwslot))
