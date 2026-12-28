# E2631 ZWRT 25.12 Snapshot · 2026-12-28

## 刷机必读

适用机型为中兴巡天 AX3000 ZXHN E2631，目标为 zx279128/generic。本次固件对应源码提交 0c02a46db27ff5d5bde9f98f3d343df7632d854e，内核为 Linux 7.3.10。首次安装前应备份配置和数据，确认原厂回退槽完整，并准备串口恢复。

全新安装的管理地址为 192.168.1.1。若上游路由器也使用该地址，先断开 E2631 的 WAN，通过 LAN 或 E2631 的 Wi‑Fi 进入管理页并调整 LAN 网段。

## 固件选择

| 文件 | 使用范围 |
| --- | --- |
| e2631-zwrt-sysupgrade.tar | 已安装 ZWRT 的设备，在 LuCI 或通过 sysupgrade 更新。升级前备份配置并做 sysupgrade -T -n 预检。 |
| e2631-zwrt-initramfs.uImage | 串口与 TFTP 临时启动、检查硬件与分区。 |
| SHA256SUMS | 下载后校验文件完整性。 |

已安装 ZWRT 的设备应使用原生更新包。若当前 ZWRT 槽保留原厂显示版本，要先用同一构建的原生更新包重装一次，逐字节匹配已安装的内核与 SquashFS 后才能恢复槽身份并继续升级。

## 本版改动

- **系统和界面。** 迁移到 ZWRT 25.12 Snapshot 和 Linux 7.3.10，使用 Design 主题。后续开发走 zwrt 分支，历史 OpenWrt 版本和标签保留。
- **双槽与内置存储。** 保留两个固件槽和独立 userdata。按槽位几何识别扩展布局，实测内置 JFFS2 15.5 MiB。运行槽更新时校验对侧原厂槽，切回原厂入口继续提供。
- **扩展存储。** 健康的 47 MiB 数据卷单独读写挂载在 /mnt/userdata。保留空白自动初始化、诊断、分离和全区复检重建。数据卷异常时系统继续使用内置 JFFS2。
- **网络。** 四个千兆网口、IPv4 NAT、IPv6 hybrid、PPPoE 和 DHCPv6-PD 已在本项目样机测试。软件连接跟踪上限提高到 32,768 条，PPE 和 IDM 使用板级预留内存。
- **无线和 Mesh。** MT7916 双 HIF，5 GHz TX19 路径、20／23 dBm 默认功率，以及 SR7010 有线 Mesh 的逐频段入网和分片应答处理。

## 验收情况

| 项目 | 结果 |
| --- | --- |
| FORESEE cd:71 | 直接启动后内置 JFFS2 15.5 MiB。已测空白 userdata 初始化、3 个测试坏块被 UBI 隔离、全区复检后标记清除并恢复 376 个可用块。 |
| SkyHigh 01:15 | 实机确认 128 MiB。将 userdata 擦空并重启后，自动格式化、创建 UBIFS 和读写挂载均通过。376 个好块，UBI 坏块数为 0，2 MiB 写入回读校验一致。 |
| 路由与 Mesh | 既有 ZWRT 候选在样机验证四个网口、IPv4、有／无 PD 的 IPv6、PPPoE 和 SR7010 两频段配置下发。 |
| 仍待覆盖 | 其余 SPI-NAND 和 Denali 实机、完整的原地升级回归，以及长期无线负载和 2.4 GHz 性能。GitHub Actions 延后。 |

[板级构建与验收说明](E2631-ZWRT.md)
