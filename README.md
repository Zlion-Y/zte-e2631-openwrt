# ZTE ZXHN E2631 · OpenWrt

[English](README.en.md) · [固件下载](https://github.com/Zlion-Y/zte-e2631-openwrt/releases/tag/v1.9.1)

中兴巡天 AX3000（ZXHN E2631，ZX279128S）的 OpenWrt 移植。v1.9.1 是迁移预发布，候选镜像已在 FORESEE F35SQA001G 批次实测。刷机前请核对机型和 [SPI-NAND 批次](docs/known-issues.md#spi-nand-part-coverage)。

> [!WARNING]
> **刷机风险**：刷机可能导致设备无法启动、配置或数据丢失，并可能需要通过串口恢复。不同硬件和闪存批次的表现可能不同。
>
> **免责声明**：本项目及固件按现状提供，不作任何保证。刷机及使用风险由操作者自行承担。

## 芯片与硬件状态

| 硬件 | 规格 |
|---|---|
| CPU | 中兴 ZX279128S，双核 Cortex-A9 @ 1 GHz |
| 无线芯片 | MediaTek MT7916AN + MT7976DN，双频 Wi-Fi 6 |
| ROM | 128 MiB SPI-NAND |
| RAM | 256 MiB DDR |

## 适配状态

| 功能 | 状态 | 说明 |
|---|---|---|
| 有线 IPv4 / IPv6 | ✅ 转发正常 | 1 个千兆 WAN 口、3 个千兆 LAN 口。IPv4 支持 PPE 硬件卸载，IPv6 由 CPU 转发。 |
| 无线硬件加速 | ⚠️ 部分卸载 | 默认 2.4 GHz HE40、5 GHz HE80。PPE/IDM 加速符合条件的 IPv4 流量，5 GHz 路由转发实测约 880–890 Mbps。[无线实测](docs/wifi-accel.md) |
| CPU 转发 | ✅ 可用 | IPv6 和无线 TCP 上传数据走 CPU。纯 CPU 转发仍可跑满千兆。 |
| 双槽与扩展存储 | ✅ 已实测 | 两个 28 MiB 固件槽可切换。47 MiB `userdata` 完成初始化并启用 extroot 后，下次重启挂载为 UBIFS `/overlay`。 |

## 刷入与回退

1. 备份配置及扩展存储数据，准备好串口恢复手段。
2. **v1.9.0 用户请停用该版本的在线更新和系统内升级。** 先用 Release 附带的 `e2631-nand-audit --scan` 检查两个固件槽。目标槽无坏块标记时，切回原厂，从 `supgrade` 上传新版 `.bin`。目标槽已报坏时，先排查槽位。
3. 新装默认管理地址为 `192.168.50.1`。首次进入时设置管理密码和 Wi-Fi 密码。需要回原厂时，确认原厂槽完整后运行 `e2631-fwslot switch` 并重启。

[版本说明](docs/relnotes-v1.9.1.md) · [坏块检测与恢复](docs/nand-marker-recovery.md)

**开发版 NAND 修复（尚待 E2631 实机验证）**　针对 [#20](https://github.com/Zlion-Y/zte-e2631-openwrt/issues/20) 加入 SkyHigh 写入修复和首启逐块擦写验证。已有损坏卷先备份，再按[离线重建流程](docs/nand-marker-recovery.md#已有损坏卷的离线重建)处理。v1.9.1 发布包不含这些改动。

若启用条件满足，第二次启动仍无法读写挂载 `/overlay`，请按固件 BUG 报告。固件保留现有坏块标记，确认误标后再按块处理。

## 构建

在 Linux 或 WSL 中运行 `make bootstrap`、`make check`、`make build`。依赖和打包步骤见 [BUILD.md](BUILD.md)。第三方材料见 [NOTICE](NOTICE)。

## 致谢

- [@xdqi](https://github.com/xdqi)（Sheldon Qi） — PPPoE 硬件转发、Wi-Fi 一致性 DMA 和 IDM 卸载。[PR #4](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/4) · [PR #5](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/5) · [PR #6](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/6)
- [@ghahramani](https://github.com/ghahramani) — H3600 移植与 Sanechips 构建基线。[OpenWrt PR #25469](https://github.com/openwrt/openwrt/pull/25469)
- [@tigaotg](https://github.com/tigaotg) — Wi-Fi 启动、PL310 和 UBIFS extroot 的实机排查。[PR #1](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/1)
- [@zwzzrl](https://github.com/zwzzrl) — WAN 口选择、IPv6 转发和 PPE 排查。
- [@zwthys-cyber](https://github.com/zwthys-cyber) — 升级校验与 CI。
- [@cubingmucus998](https://github.com/cubingmucus998/zte-zx279128s-recon) 和 [@cnjn](https://github.com/cnjn) — 设备树、分区与同平台驱动研究。
- OpenWrt、Linux 和 mt76 的上游维护者。
