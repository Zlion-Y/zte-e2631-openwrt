# E2631 全量还原差距表（只读分析，2026-12-04）

> 目标：把「这块板子的硬件与厂商功能全部还原」拆成可勾选的项，逐条标出
> **已做 / 部分 / 未做 / 明确不做**，并给出证据位置。
> 依据只有两类：仓库自身（代码、`docs/known-issues.md`、`re/ffe/NOTES.md`）
> 和原厂 8B8 固件的只读产物（rootfs 清单、vmlinux/tm.ko/switch.ko 反汇编）。
> **没有真机验证的项一律标「未验证」**，不当结论用。

## 1. 硬件外设

| 外设 | 状态 | 缺口 / 说明 |
|---|---|---|
| UART0/1、SPI-NAND、GPIO、pinctrl、RCC/CRPM、SCU/GIC、L2C-310、TWD、SMP、syscon-reboot | 已做 | — |
| MDIO + GMAC（4 口） | 已做 | PHY 地址/面板映射在 v1.3 后已对齐 |
| PCIe0/1（MT7916） | 已做 | 冷启动首次固件下载约 1/3 失败（`WIFI-COLD-BIND-HANG`，open） |
| LED / 按键 | 已做 | 状态机在 v1.3 重写 |
| 温度传感器 `0x94100034` | **未做（明确不做）** | 厂商私有 `zxic,tempsensor`，上游无驱动；refs-local 硬件视图写「寄存器语义（不做）」 |
| USB（dwc2/dwc3） | **未做（硬禁用）** | 上游无胶水，且启用会挂机；要还原得先解决挂机 |
| I2C0/1、SSP、TDM、MMC/SD、Denali NAND | 未做 | 板上无器件或本机不用，属合理缺口 |
| 交换/NPU（npp/tm/pp） | 部分 | 不是独立 DT 节点；能力见第 2 节 |

## 2. 网络加速（原厂 vs 现方案）

| 能力 | 原厂实现 | 现状 | 缺口 |
|---|---|---|---|
| IPv4 有线卸载 | PPE 分类器（4.1 里叫 spa_*） | 已做，395 Mbps 持续、CPU 7% | — |
| IPv6 卸载 | `npu_ipv6_l3tcp{up,down}_cap` 分类器 + IPv6 SNAT/DNAT RAM + NPTv6 + local-IPv6 寄存器 | **未做**：IPv6 ethertype trap 常开，全程走 CPU | 需要整套 IPv6 分类器；`PPE-IPV6-TCP` 只是 mitigated |
| PPPoE | 包修改器 + SUB 表 + session RAM | 下行已做；**上行 UDP 无 MTU 判断**，超 1472 不卸载 | 已定位：不是本机端口限制，见 §2.1；**建议维持现状** |
| L2 / 组播 flush 联动 | `ffe_flush_flow_by_conntrack` + maddr4/maddr6 | 未做 | 组播与 L2 表变更不联动 |
| QoS / ADM 选队 | `CSPKernel_QoS_*`（vendor vmlinux） | 未做（未装 SQM） | 整套调度器 |
| ACL fast-L3 session（tm.ko 520×60 B 表） | `zte_api_fast_l3_session_add` | **未实现**（本次已静态还原全链路） | 字段语义已够，缺真机读回 |
| Wi-Fi 直通（IDM/NPP） | `idm_skb_stack_*` + `Kernel_ASEND` | 部分：v1.9.0 实测 848–867 Mbps，但自述「Wi-Fi 加速为部分卸载」 | 环耦合与调度未还原 |
| 组播硬件转发 | `ipv6_multicast_*` / `npu_cap_pps_*` | 未做 | cap backend 未拆 |

### 2.1 PPPoE 上行 MTU：已定位，结论是不用改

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

结论：**本机端口最大帧长是 12288 B，远大于 1522**，所以超 MTU 的包不是被本机
端口丢掉的，而是在对端（1500 MTU 的网卡/OLT）被判超长。硬件层面没有“判断”可做，
`nf_flow_table` 也不携带包长信息——**“上行 UDP 不卸载”就是正确策略**，
不需要改代码。这一项从“待实现”改为“已确认无需实现”。

## 3. Wi-Fi 功能

| 项 | 现状 |
|---|---|
| 2.4G / 5G 双频、WPA、SSID/密码持久化 | 已做并实测 |
| 5G **160 MHz（HE160）** | **未开**：原厂运行态即 `PowerUpVHT160=0`，本仓库无任何 160 配置；实测都是 HE80 |
| MT7916 关联硬死机 | v1.3 后未复现，但没做对照实验，保持 open |
| 冷启动绑定失败 | open，靠开机自愈脚本兜底 |

## 4. 存储

| 项 | 现状 |
|---|---|
| 47 MiB userdata + 可选 UBIFS extroot | 已做（可选、三重门控） |
| JFFS2 → UBIFS 迁移 | **未做**：whiteout/xattr/断电原子性未解决，PR#1 原型未收录 |
| 坏块标记检测/单块恢复 | 工具已做，**真机误标验收未完成** |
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
- **ZTE mesh 控制器**：已打包但从未在 E2631 运行（`ZTE-MESH-CONTROLLER`，open）。
- **温度监控**：无（见第 1 节）。

## 6. 仅缺真机验收（受“不刷机”约束）

1. slot-0 实际启动；
2. `/dev/mem` 读回（`FWSTATE-NEEDS-DEVEMEM`）；
3. 真 ISP 的 PPPoE 线路；
4. IPv6 trap 修复的回归复测；
5. ACL / 表项写回校验（本次静态分析的天然下一步）。

## 7. 结论

- **可做且不需要新逆向**：PPPoE 上行 MTU 判断、软件 IGMP/MLD snooping 开关与验证、
  温度只读 hwmon（需真机定标）。
- **需要新逆向**：IPv6 分类器与 NAT6、QoS/ADM、IDM↔NPP 环、cap backend。
- **建议维持不做**：HE160（原厂自己关着）、USB（会挂机）、I2C/SSP/TDM/MMC（无器件）。
