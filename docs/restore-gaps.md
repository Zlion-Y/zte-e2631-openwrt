# E2631 全量还原差距表（只读分析，2026-12-04）

> 目标：把「这块板子的硬件与厂商功能全部还原」拆成可勾选的项，逐条标出
> **已做 / 部分 / 未做 / 明确不做**，并给出证据位置。
> 依据只有两类：仓库自身（代码、`docs/known-issues.md`、`re/ffe/NOTES.md`）
> 和原厂 8B8 固件的只读产物（rootfs 清单、vmlinux/tm.ko/switch.ko 反汇编）。
> **没有真机验证的项一律标「未验证」**，不当结论用。

下文的 NAND、无线、Mesh 和存储状态已按 V1.9.4 更新。原厂寄存器部分仍基于 8B8 的静态分析。
[正式版验收](relnotes-v1.9.4.md)

## 1. 硬件外设

| 外设 | 状态 | 缺口 / 说明 |
|---|---|---|
| UART0/1、SPI-NAND、GPIO、pinctrl、RCC/CRPM、SCU/GIC、L2C-310、TWD、SMP、syscon-reboot | 已做 | — |
| MDIO + GMAC（4 口） | 已做 | PHY 地址/面板映射在 v1.3 后已对齐 |
| PCIe0/1（MT7916） | 已做 | 5 GHz TX19 可走第二路 HIF。已验收冷启动和中断后的单 HIF 回退，跨批次长时间验证待做。 |
| LED / 按键 | 已做 | VID 31 红灯异常仍待同批次复核。[Issue #19](https://github.com/Zlion-Y/zte-e2631-openwrt/issues/19) |
| 温度传感器 `0x94100034` | **未做（明确不做）** | 厂商私有 `zxic,tempsensor`，上游无驱动；refs-local 硬件视图写「寄存器语义（不做）」 |
| USB（dwc2/dwc3） | **未做（硬禁用）** | 上游无胶水，且启用会挂机；要还原得先解决挂机 |
| I2C0/1、SSP、TDM、MMC/SD | 未做 | 当前板级移植未接入 |
| Denali 并行 NAND | 已集成，待真机 | 与 SPI-NAND 共用分区布局，已有离线验证。实际并行 NAND 批次待验收。[并行 NAND 覆盖](nand-parallel-coverage.md) |
| 交换/NPU（npp/tm/pp） | 部分 | 不是独立 DT 节点；能力见第 2 节 |

## 2. 网络加速（原厂 vs 现方案）

| 能力 | 原厂实现 | 现状 | 缺口 |
|---|---|---|---|
| IPv4 有线卸载 | PPE 分类器（4.1 里叫 spa_*） | 已做，395 Mbps 持续、CPU 7% | — |
| IPv6 卸载 | `npu_ipv6_l3tcp{up,down}_cap` 分类器 + IPv6 SNAT/DNAT RAM + NPTv6 + local-IPv6 寄存器 | **未做**：IPv6 ethertype trap 常开，全程走 CPU | 需要整套 IPv6 分类器；`PPE-IPV6-TCP` 只是 mitigated |
| PPPoE | 包修改器 + SUB 表 + session RAM | 已实测下行和符合条件的上行转发。上行 UDP 保持软件路径 | 厂商端口帧长见 §2.1，实际 ISP 环境待复测 |
| L2 / 组播 flush 联动 | `ffe_flush_flow_by_conntrack` + maddr4/maddr6 | 未做 | 组播与 L2 表变更不联动 |
| QoS / ADM 选队 | `CSPKernel_QoS_*`（vendor vmlinux） | 未做（未装 SQM） | 整套调度器 |
| ACL fast-L3 session（tm.ko 520×60 B 表） | `zte_api_fast_l3_session_add` | **未实现**（本次已静态还原全链路） | 字段语义已够，缺真机读回 |
| Wi-Fi 直通（IDM/NPP） | `idm_skb_stack_*` + `Kernel_ASEND` | 部分。符合条件的有线 WAN → Wi-Fi IPv4 流量可卸载，少数无线到有线的 ACK/UDP 也可卸载 | STA → AP 无线桥接走 CPU，吞吐优化暂缓。[无线数据路径](wifi-accel.md#无线中继与硬件卸载) |
| 组播硬件转发 | `ipv6_multicast_*` / `npu_cap_pps_*` | 未做 | cap backend 未拆 |

### 2.1 原厂端口帧长与 PPPoE 上行 MTU

顺着 `zte_api_sw_other_set_onu_mtu` → `sdet_set_maxframe_length` 挖到厂商的端口帧长初始化：

```
tm_pon_npp_sdet_initial (tm.ko 0x3f318)
  for (port = 0; port < 5; port++)
      sdet_set_maxframe_length(port, 12288);      /* 0x3000，14-bit 字段 */
  sdet_set_minframe_length(12);
```

寄存器描述符（tm.ko `.data` 里的 28 B 表项，含端口 0..4）给出 per-port 位置：

| 端口 | TM 偏移 | 位域 |
|---:|---:|---|
| 0 | `0x71000` | `[29:16]` |
| 1 | `0x71094` | `[13:0]` |
| 2 | `0x71094` | `[29:16]` |
| 3 | `0x71095` | `[13:0]` |
| 4 | `0x71095` | `[29:16]` |

原厂初始化将本机端口的帧长上限设为 12288 B。该值只描述端口接收上限，超 MTU 数据包
在哪一段丢弃仍需在线路上定位。当前驱动保持 PPPoE 上行 UDP 的软件路径。

## 3. Wi-Fi 功能

| 项 | 现状 |
|---|---|
| 2.4G / 5G 双频、WPA、SSID/密码持久化 | 已做并实测 |
| 5G **160 MHz（HE160）** | **未开**：原厂运行态即 `PowerUpVHT160=0`，本仓库无任何 160 配置；实测都是 HE80 |
| MT7916 关联硬死机 | v1.3 后未复现，但没做对照实验，保持 open |
| 冷启动绑定失败 | 已验收双 HIF 初始化中断后的单 HIF 回退，根因和跨批次失败率仍待确认 |

## 4. 存储

| 项 | 现状 |
|---|---|
| 47 MiB userdata + UBIFS extroot | 空白分区可首启初始化，挂载失败可回退到内置 JFFS2 |
| JFFS2 → UBIFS 迁移 | 已通过普通文件迁移验收，POSIX ACL 和迁移断电仍有验证边界 |
| 坏块扫描与整区重建 | `--rebuild` 已在 FORESEE `cd:71` 和 SkyHigh `01:15` 验证。两台均完成故障回退、人工误标清除及重启读写。两次均失败的隔离路径由故障注入覆盖 |
| 部分 SPI-NAND 型号 | 未在 E2631 验证（DS35Q1GA/GB、DS35M1GA） |

## 5. 厂商功能面（rootfs 证据）

原厂 rootfs（8B8）根目录带这些插件目录，现固件均无对应实现：

- `DPIPlugin/`、`DPITMP/` —— 深度包检测 / 应用识别
- `UUPlugin/` —— 网易 UU 游戏加速
- `owdptsplugin/`、`owjdxbplugin/` —— 厂商业务插件（名称未展开）
- 厂商自有 `cspd.igmpproxy_task_{asy,snd}` —— 组播代理（非 igmpproxy）

另：

- **IGMP/MLD snooping（软件）**：仓库无任何配置或验证记录；属内核 bridge 自带能力，
  跨网段组播才需要 `igmpproxy`，未安装。
- **中兴有线 Mesh**：E2631 作为 SR7010 子节点入网及管理 E3710 的路径分别已测。无线回程切换待验收。
- **温度监控**：无（见第 1 节）。

## 6. 待验证

1. 并行 NAND 样机的 ECC/OOB 读写、双槽与 47 MiB 恢复。
2. 更多批次的双 HIF 冷启动和长时间吞吐。
3. 真实 ISP PPPoE 线路的大包和双向流量回归。
4. IPv6 软件转发已通过基本验收。原厂 ACL fast-L3 仍是静态研究，诊断写入原型保持独立。[PR #11](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/11)

## 7. 结论

- **可独立验收**：PPPoE 实际链路和软件 IGMP/MLD snooping。
- **需要新逆向**：IPv6 分类器与 NAT6、QoS/ADM、IDM↔NPP 环、cap backend。
- **建议维持不做**：HE160（原厂自己关着）、USB（会挂机）、I2C/SSP/TDM/MMC（无器件）。
