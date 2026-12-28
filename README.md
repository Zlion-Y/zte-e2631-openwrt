# ZTE ZXHN E2631 · ZWRT

[English](README.en.md) · [版本说明与验收](docs/E2631-release-notes.md) · [历史 OpenWrt 版本](https://github.com/Zlion-Y/zte-e2631-openwrt/tree/archive/openwrt)

中兴巡天 AX3000（ZXHN E2631，ZX279128S）的 ZWRT 移植。基于 ZWRT 25.12 Snapshot 和 Linux 7.3.10，沿用上游 LuCI 布局与 Design 主题。FORESEE `cd:71` 和 SkyHigh `01:15` 两个 SPI-NAND 批次已通过 47 MiB 扩展存储验收。[板级适配与闪存说明](docs/E2631-ZWRT.md)

> [!WARNING]
> **刷机风险。** 刷机可能导致设备无法启动、配置或数据丢失，并可能需要通过串口恢复。不同硬件和闪存批次的表现可能不同。
>
> **免责声明。** 本项目及固件按现状提供，刷机及使用风险由操作者自行承担。

## 芯片与硬件状态

| 硬件 | 规格 |
|---|---|
| CPU | 中兴 ZX279128S，双核 Cortex-A9 @ 1 GHz |
| 无线芯片 | MediaTek MT7916AN + MT7976DN，双频 Wi‑Fi 6 |
| ROM | 128 MiB SPI-NAND 已有两种批次完成实机验收。其余批次与 128 MiB 并行 NAND 待实机验证。 |
| RAM | 256 MiB DDR，设备树为 PPE／IDM 预留 DMA 内存。 |

## 适配状态

| 功能 | 状态 | 说明 |
|---|---|---|
| 有线 IPv4 / IPv6 | ✅ 已实测 | 1 个千兆 WAN 口、3 个千兆 LAN 口。IPv4 支持 PPE 硬件卸载，IPv6 由 CPU 转发。已验证 PPPoE 及有／无 DHCPv6-PD 两种上游环境。 |
| 无线硬件加速 | ⚠️ 部分卸载 | MT7916 双 HIF，5 GHz TX19 使用第二路 PCIe。PPE／IDM 加速符合条件的 IPv4 流量。双频基础收发已通过，2.4 GHz 速率与延迟待专项验收。 |
| 双槽与扩展存储 | ✅ 已实测 | 两个 28 MiB 固件槽。扩展布局的内置 JFFS2 实测 15.5 MiB，独立的 47 MiB `userdata` 挂载到 `/mnt/userdata`。数据卷异常时系统继续使用内置 JFFS2。 |
| 有线 Mesh | ✅ 已实测 | 内置 ZMesh。E2631 可作为 SR7010 的有线子节点入网，接收两个频段的配置。 |
| 板级状态 | ✅ 可用 | 支持读取 SoC 温度和 CPU 占用。软件连接跟踪默认上限为 32,768 条。 |

## 刷入与回退

1. 备份配置和扩展存储数据，准备串口恢复手段。首次安装从完整的 E2631 原厂系统开始，已刷 OP 的设备先切回原厂。原厂网页首装件的状态见版本说明。
2. 已运行 ZWRT 的设备使用对应的原生 `sysupgrade.tar`，升级前先运行 `sysupgrade -T -n` 预检。需要通过串口和 TFTP 临时启动时，使用 `initramfs.uImage`。
3. 新装默认管理地址为 `192.168.1.1`。上游路由器也使用这个地址时，可先断开 WAN，再进入管理页调整 LAN 网段。回退前确认对侧原厂槽完整，再使用 LuCI 系统菜单的「切回原厂系统」。

[刷机必读](docs/E2631-release-notes.md#刷机必读) · [升级与存储恢复](docs/E2631-ZWRT.md#验收)

`e2631-userdata-init --rebuild` 会清空整个 47 MiB 分区并逐块复检。操作前请备份可读文件，并确认系统已从可写的内置 JFFS2 启动。

## 构建

在 Linux 或 WSL 中更新并安装 feeds，选择 `zx279128/generic/zte_zxhn-e2631` 后构建。额外插件可通过 `scripts/configure-firmware.py` 或 `make menuconfig` 选择。[本地构建步骤](docs/E2631-ZWRT.md#标准构建) · [ZWRT 上游](https://github.com/fxfall/ZWRT/tree/next)

## 致谢

- [@xdqi](https://github.com/xdqi)（Sheldon Qi） — PPPoE 硬件转发、Wi-Fi 一致性 DMA 和 IDM 卸载。[PR #4](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/4) · [PR #5](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/5) · [PR #6](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/6)
- [@ghahramani](https://github.com/ghahramani) — H3600 移植与 Sanechips 构建基线。[OpenWrt PR #25469](https://github.com/openwrt/openwrt/pull/25469)
- [@tigaotg](https://github.com/tigaotg) — Wi-Fi 启动、PL310 和 UBIFS extroot 的实机排查。[PR #1](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/1)
- [@zwzzrl](https://github.com/zwzzrl) — WAN 口选择、IPv6 转发和 PPE 排查。
- [@zwthys-cyber](https://github.com/zwthys-cyber) — 升级校验与 CI。
- [@cubingmucus998](https://github.com/cubingmucus998/zte-zx279128s-recon) 和 [@cnjn](https://github.com/cnjn) — 设备树、分区与同平台驱动研究。
- OpenWrt、Linux 和 mt76 的上游维护者。
- ZWRT 上游维护者和贡献者。
