# 刷机必读

**刷机失败可能导致设备无法启动（变砖）。请在刷入前备份重要数据，并确认自己能拆机接 TTL、进入 U-Boot 和恢复原厂固件。**

救砖时，参考博客中的 TTL 接线和进入 U-Boot 步骤。E2631 请使用对应型号的中兴原厂升级包，**不要使用博客里的 118 MB 整片镜像，也不要执行整片 NAND 擦写**。[TTL 接线参考](https://blog.zlion.top/posts/e2633-research-ttl/)

将电脑的有线网卡设为静态 IP `192.168.1.100`，开启 TFTP 服务，将原厂升级包重命名为 `upgrade.bin` 并放入 TFTP 根目录。在 U-Boot 中执行 `ugrade version`，确认输出 `done` 后再执行 `reset`。[原厂包恢复流程](https://github.com/Zlion-Y/zte-e2631-openwrt/releases/tag/v1.9.1)

本版对照了原厂 SPI-NAND 和 Denali 并行 NAND 两条驱动路径，离线核查覆盖几十个闪存条目。实际刷机和 47 MiB 恢复验收覆盖了 FORESEE `cd:71` 和 SkyHigh `01:15` 两个 SPI-NAND 批次。其他批次仍可能刷机失败。**优先推荐先切回原厂系统，再通过原厂 `supgrade` 页面刷入。** 从本版起同时提供 OpenWrt 直升包。[SPI-NAND 覆盖](nand-128m-coverage.md) · [并行 NAND 覆盖](nand-parallel-coverage.md)

## E2631 OpenWrt V1.9.4

### 固件选择

| 文件 | 使用方式 |
| --- | --- |
| `e2631-openwrt-v1.9.4-stock-web.bin` | 推荐路径。切回原厂系统，从 `supgrade` 页面手动上传。 |
| `e2631-openwrt-v1.9.4-unified.bin` | 已运行 OpenWrt 的设备可从 LuCI 手动上传，原地更新当前 OpenWrt 槽。 |
| `SHA256SUMS` | 刷入前核对所选固件的 SHA-256。 |

走 OpenWrt 直升前，运行 `e2631-fwslot upgrade-check` 和 `e2631-nand-audit --scan` 核对原厂回退槽及目标槽状态，再用 `sysupgrade -T` 预检镜像。如果回退槽完整性校验失败，或目标槽的固件写入区域已有坏块标记，请停止刷写。仍在 v1.9.0 的设备请走原厂网页路径。[升级与回退说明](updates.md) · [v1.9.0 迁移要求](https://github.com/Zlion-Y/zte-e2631-openwrt/releases/tag/v1.9.1)

直升镜像已通过公开 v1.9.1 的镜像检查器校验。原地刷写实机测试从 v1.9.3 升到了本版候选包，v1.9.1 到本版的完整真机直升尚未单独验收。

### 本版改动

- **47 MiB 扩展存储。** 已损坏卷无法挂载时可回退到内置 JFFS2。手动运行 `e2631-userdata-init --rebuild` 会清空全部 `userdata`，逐块擦写回读，包括已有标记的块。首次失败会重测，两次都失败且确认能持续隔离的块才会跳过，完成全区验收后重建 UBIFS。[NAND 恢复说明](nand-marker-recovery.md)
- **双 HIF 与中兴有线 Mesh。** 保留 MT7916 双 HIF 和启动异常后的单 HIF 回退。已在 SR7010 上验证 E2631 作为有线子节点入网，2.4 GHz 和 5 GHz 配置均下发成功。
- **IPv6 和 LuCI。** 默认启用 IPv6 hybrid，下游在上游无 PD 时可获取公网 IPv6，有 PD 的路径也通过了隔离测试。Argon 更新到 3.2.3，Mesh 节点详情优先显示硬件型号。

### 可选 APK

- `sing-box-1.14.11-r1.apk`，面向本机 `arm_cortex-a9` 软浮点环境构建。[sing-box v1.14.11](https://github.com/SagerNet/sing-box/releases/tag/v1.14.11)
- `luci-app-homeproxy-2026.10.02-r2.apk`，内置简体中文翻译，LuCI 使用简体中文时直接显示中文界面。[HomeProxy 上游快照](https://github.com/immortalwrt/homeproxy/tree/fadaa676104f59ff6ace480a780a258d846d0aec)

在 47 MiB `userdata` 已经以 UBIFS 读写挂载且空间充足时，把两个 APK 一并上传安装。旧版独立中文包可以保留，也可以卸载。SHA-256 列在 `SHA256SUMS` 中。

实机验证了从旧版 HomeProxy 和独立中文包升级。卸载旧中文包后，LuCI 仍能从主包读取简体中文。HomeProxy 生成的配置通过 sing-box 校验，sing-box 的本地回环代理测试也已通过。
