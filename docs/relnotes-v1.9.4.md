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

### 本版改动

- **闪存与 47 MiB 扩展存储。** 同一固件按硬件启动模式选择 SPI-NAND 或 Denali 并行 NAND，改善部分 SPI-NAND 型号的页写入和坏块识别。首启可初始化空白 `userdata` 或复用健康 UBIFS 卷。启动时挂载失败会回退到可用的内置 JFFS2。
- **手动重建 `userdata`。** `e2631-userdata-init --rebuild` 会清空 47 MiB 分区，逐块擦写并回读，已有坏块标记的块也会重测。首轮失败换图样再试，两次均失败且确认能持续隔离的块会跳过，全部验收完成后重建 UBIFS。执行前请备份该分区的配置、插件和文件。[NAND 恢复说明](nand-marker-recovery.md)
- **无线双 HIF。** MT7916 双 HIF 初始化成功后，5 GHz 的 TX19 发送队列走第二路 PCIe，2.4 GHz 仍走主路。启动检测到上次双 HIF 初始化中断时，会以单 HIF 重试并恢复两个频段的 AP。两个默认 AP 分别使用从本机 MAC 派生的 BSSID，保留已有的手动设置。[无线实现与测试说明](wifi-accel.md)
- **中兴有线 Mesh。** 补齐逐频段入网、分片应答处理和设备信息上报。E2631 可作为 SR7010 的有线子节点接收两频段配置，也可识别 LAN 侧接入的 E3710。拓扑优先显示硬件型号，详情分别显示主机名与固件版本。
- **IPv6 与 LuCI。** 默认使用 IPv6 hybrid。上游提供 PD 时在 LAN 下发委派前缀，无 PD 时通过 RA、DHCPv6 和 NDP 转发接入。Argon 更新至 3.2.3。

### 可选 APK

- `sing-box-1.14.11-r1.apk`，面向本机 `arm_cortex-a9` 软浮点环境构建。[sing-box v1.14.11](https://github.com/SagerNet/sing-box/releases/tag/v1.14.11)
- `luci-app-homeproxy-2026.10.02-r2.apk`，内置简体中文翻译，LuCI 使用简体中文时直接显示中文界面。[HomeProxy 上游快照](https://github.com/immortalwrt/homeproxy/tree/fadaa676104f59ff6ace480a780a258d846d0aec)

在 47 MiB `userdata` 已经以 UBIFS 读写挂载且空间充足时，把两个 APK 一并上传安装。旧版独立中文包可以保留，也可以卸载。SHA-256 列在 `SHA256SUMS` 中。

### 验收情况

| 项目 | 结果 |
| --- | --- |
| 刷机与回退槽 | FORESEE 样机走通原厂网页刷入 v1.9.3，再原地升级至 v1.9.4 候选版，原厂回退槽校验通过。正式包与候选版内核一致，根文件系统仅更新版本号及关联 APK 元数据。正式直升包通过实机 `sysupgrade -T` 及公开 v1.9.1 的镜像检查器校验。 |
| 47 MiB 故障恢复 | FORESEE `cd:71` 和 SkyHigh `01:15` 样机分别构造了损坏 UBIFS 卷和人工坏块标记。两台均回退到内置 JFFS2，逐块重建后各恢复 376 个可用块。重启复查人工标记已清除，UBIFS 读写挂载，2 MiB 写入回读校验一致。 |
| 双频无线 | v1.9.4 候选版在 FORESEE 样机确认 5 GHz TX19 走第二路 PCIe，两个 AP 在线。SkyHigh 样机验证了双 HIF 初始化中断后自动回退，两个 AP 均恢复。v1.9.2 的实机断电冷启动测试还验证了双 HIF 自动启用，以及 2.4 GHz、5 GHz 终端分别完成关联和数据收发。 |
| 有线 Mesh | SkyHigh 样机作为 SR7010 的有线子节点完成两频段配置下发，桥接客户端可向上游获取地址并访问网关。另在 v1.9.3 实测 E3710 经 LAN2 千兆接入，型号显示正确。 |
| IPv6 | v1.9.3 实机在上游无 PD 时，隔离 LAN 客户端取得公网 IPv6 地址和默认路由，外网 IPv6 探测通过。有 PD 的下发路径通过隔离测试。 |
| 可选 APK | 签名校验通过。实机安装完成后，从旧 HomeProxy 和独立中文包升级无冲突，卸载旧中文包后依然显示中文。HomeProxy 生成的配置通过 sing-box 校验，本地回环代理请求成功。 |

公开 v1.9.1 到本版的整机直升、并行 NAND 真机刷写以及 Mesh 有线转无线回程尚未单独验收。连续两轮均失败后的坏块隔离由故障注入覆盖。重建迁移已验证普通文件，测试环境的 UBIFS 不支持 POSIX ACL。

#### 双 HIF 吞吐参考

以下为 v1.9.2 双 HIF 基线在 FORESEE 样机上的实际下行数据，按路由器 AP 的发送字节计数计算。2.4 GHz 使用 HE40，5 GHz 使用 HE80，并发结果取同一测试时段内的采样中位数。v1.9.4 正式包尚未单独复跑吞吐测试。

| 测试场景 | 2.4 GHz 下行 | 5 GHz 下行 |
| --- | ---: | ---: |
| 单频分别测速，各两轮 | 216／195 Mbps | 847／857 Mbps |
| 双频并发 | 219 Mbps | 741 Mbps |
