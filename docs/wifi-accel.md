# Wi-Fi 转发加速（ZX279128S / MT7916）

MT7916 在 mt76 上能用，但默认走纯 CPU 路径：5G HE80 做路由转发（WAN→Wi-Fi
下载）只有 ~200 Mbit/s，两颗 A9 都吃满。瓶颈不在 mt76/mac80211 协议栈，而在
**非一致性 DMA 的缓存维护**——这颗 SoC 为硬件缺陷打了 `CONFIG_CACHE_L2X0_IO_LOCK`
（见基座补丁 005），所有 L2C 维护和设备读都抢一把全局 irqsave 锁，而 Wi-Fi 的每个
TX 缓冲 map/unmap、每次 gmac RX 从不可缓存的 BMU 池 memcpy，都要过这把锁。

本层复刻原厂固件的做法，让**载荷不再触发缓存维护**，不碰 mt76 的协议逻辑。

## ACP 一致性 PCIe DMA

原厂 4.1 内核在 `zx279128_init_machine()` 里打开 Cortex-A9 的 Accelerator
Coherency Port（`CONFIG_IO_CACHE_COHERENCY`），其 mt7916.ko 用 `coherent=1`
建立 DMA——于是 MT7916 的 DMA 经 ACP 窥探 CPU 缓存，**完全不做缓存维护**。6.18
移植此前没有程序这块。

- 设备树给两个 PCIe 控制器加 `dma-coherent`，并新增 `acp@a20000` 节点（寄存器块）。
- `arch/arm/mach-zte/zx279128s.c` 在 `postcore_initcall`（早于平台设备探测）读该节点、
  写 5 个寄存器打开 ACP 窗口（复刻原厂取值）。窗口未开时标 `dma-coherent` 会损坏内存，
  故两者绑定：映射不到节点就 panic。
- 窗口开后，`arch_setup_dma_ops()` 把 MT7916 标为一致性，`dma_map/unmap`、page_pool
  同步全变 no-op。
- ⚠ 只触碰已知寄存器：读 `0x00a20400` 以上会挂总线触发看门狗重启。

## mt76：一致性设备写寄存器免 outer_sync

ARM 上 `writel()` = `dsb` + `outer_sync()` + store，`outer_sync()` 排空 L2C 以保证
写入非一致性内存的描述符先落 DRAM；本 SoC 上它还对每次寄存器写抢那把全局 L2C 锁。
一致性（ACP）设备经缓存读描述符，排序只需 `dsb(st)`。`mmio.c` 据 `dma_dev_need_sync()`
在 `mt76_mmio_init()` 选一套 `*_coherent` 总线操作（`CONFIG_OUTER_CACHE_SYNC` 下）。

## mt7915：站点 WTBL 轮询限频（`sta_poll_ms`）

`mt7915_mac_sta_poll()`（每活动站点约 10 次 PCIe 读）原本每个 tx-free 事件都跑；这些读在
本 SoC 走全局锁，主导了 TX 完成路径。数据纯属统计，故限频（默认 50 ms），饱和时 +8~10%。

## gmac RX：经可缓存别名拷贝

`zx_eth_rx()` 逐帧从 `dma_alloc_coherent()`（本 SoC 上映射为不可缓存）的 BMU 池 memcpy
进 skb，1514 字节在 A9 上约 8 µs，是转发到 Wi-Fi 时 RX 核上最大的单项。改为经该池的
**可缓存别名**拷贝，并在拷贝前按物理地址失效该帧的缓存行（L1 + 外层 L2C）：约 4.7 µs。
别名只读、且总在失效之后读，绝不持有脏行、也不会读到陈旧字节；写入池的 TX 仍用不可缓存映射。

## CPU 布置

`e2631-netune` 把 gmac 的 RPS/XPS 与中断放 CPU1，mt76-tx 工作线程放 CPU0，两核分担。

## 结果

AX211 5G HE80、本地路由测试床实测：原 ~200 Mbit/s → **~450 Mbit/s**，两核仍有余量。
数据完整性：300 MB / 1 GiB 下载 sha256 与有线一致。把 Wi-Fi 站点流进一步交给 NPP 的 IDM
引擎硬件直通（更接近原厂、路由转发可到 ~880 Mbit/s）是在此基础上的下一层。

## NPP IDM：IPv4 下行和部分上行卸载

一致性 DMA 把 CPU 路径的每包成本压下来，但 Wi-Fi 流仍走 CPU 转发：PPE 的硬件流表只认
交换口入口，站点在 Wi-Fi 口、PPE 够不着。原厂的做法是 **NPP 的 IDM 口**（Inter-Dispatch
Module，网桥 6 口 = IDM0）——PPE 做完硬件 NAT 后把帧交给 IDM，驱动不经交换、不经 gmac
DMA、不经路由/netfilter 直接收走。本层复刻它。

**下行（WAN→站点）：** nf_flow_table 给一条出口是 LAN 网桥的流（站点在 overlay 的 Wi-Fi
口上，PPE 流表覆盖不到，于是回退成"出网桥"）——`zx279128s-ppe.c` 把它的硬件出口设成
IDM(6 口)。帧到 `zx279128s-idm.c` 时 MAC/NAT 已改好，RX 缓冲是引擎直接写入、随后变成 skb
的页片（`napi_build_skb`，零拷贝），直接 `dev_queue_xmit` 给网桥,网桥 FDB 选出 Wi-Fi 口。

**上行（站点→WAN）：** PPE 把 IDM TX 环上的帧当作 6 口收到的帧处理。所以在 Wi-Fi netdev 上
挂 `NF_NETDEV_INGRESS` 钩子（在网桥之前），命中 PPE 已有上行表项的流就改塞进 IDM TX 环。
只卸载**纯 TCP ACK**（和 UDP）：GRO 已先跑，上行数据段是合并后的大 skb，超过 IDM 的 2 KiB
缓冲；且把一条流劈成两条路会乱序。握手/拆连(SYN/FIN/RST)、将尽的 TTL、分片、带 IP 选项的
都留给 CPU。IPv6 上下行也由 CPU 转发，目前的 PPE 流表只支持 IPv4。

**一致性前提：** IDM 的 DMA 也经 ACP 窗口（DTS `idm` 节点标 `dma-coherent`），所以环和缓冲
是普通可缓存内存、免缓存维护，门铃只需 `dsb(st)`（不走 outer_sync 的全局 L2C 锁）。引擎跨
re-init 保留环位置和空闲计数（没找到复位位），故每次启动只初始化一次、运行中不拆。

**结果：** AX211 5G HE80、本地路由测试床实测 5G 路由转发 **~450 → ~880 Mbit/s、单流 ~890**，
两核仍有余量；1 GiB 下载 sha256 与源一致；IDM 零 bad_len/nomem、上行 ACK 卸载计数正常、
中断模式无风暴。运行态在 `/sys/kernel/debug/92000000.ethernet/idm`。运行时开关(A/B)：
模块参数 `zx279128s-eth.idm=`（下行）、`idm_up=`（上行 ACK）。

## RC5 收包中断合并实验

E2631 FORESEE 样机运行 RC4 时，5 GHz 下行约 945 Mbps 的区间内，IDM 每秒约 8,200 次中断，
线程化 NAPI 占约 47% 单核。RC5 增加 `/sys/module/zx279128s_eth/parameters/idm_coalesce_us`，
默认 `0`。`125` 或 `200` 可用于同速率对照。处理完一批包后，NAPI 在短暂屏蔽 RX 中断期间定时再取一批，
空轮询恢复中断。原有丢中断兜底轮询仍在。该参数仅在 IDM 中断模式生效。

同一台手机、同一信道和相同吞吐下，交替测 `0 → 200 → 0`，记录两核 CPU、IDM IRQ、
`polls`、`empty_polls`、`budget_polls`、吞吐、重传和小流量延迟。置回 `0` 即恢复原中断时序。
RC5 的首次配置也会用每台设备 `tag` 中的 MAC 为两个默认 AP 派生独立 BSSID，已有手动 MAC 设置优先。

## RC6 发送完成批量回收实验

RC5 的手机测速中，中断合并把约 952 Mbps 下行时的 IDM 硬中断从每秒 8,436 次降到 13 次，
双核平均占用从 78.0% 降到 75.9%。另一次约 738 Mbps 的指令采样同时看到 IDM/网桥交付、
`mac80211` 发送调度和 `mt76` 发送完成线程占用 CPU。

RC6 在 MT7916 的非 WED 发送完成路径上增加 `/sys/module/mt7915e/parameters/tx_free_batch`。
设为 `Y` 后，同一通知及同一 WCID 的 token 每次最多回收 16 个，完成状态和释放包仍在锁外处理。
默认 `N`，无需重载驱动即可切换。对照时把 IDM 合并固定在 `0`，记录相同吞吐下的每核 CPU、
`mt76` 发送完成采样、重传和位于首个 PHY 的 `mt76` debugfs 目录下的 `tx_free_batch_calls`、
`tx_free_batch_tokens`。两计数的增量比值给出实际平均批量。单 token 通知沿用原路径。

## RC7 IDM RX 缓冲回收实验

原厂 8B8 的 IDM 和 MT7916 会重复使用收发缓冲。RC7 在 IDM RX 环使用 Linux page pool
保留页的 DMA 映射。MT7916 发送完成释放 skb 后，页片可用于下次补环。包仍走网桥现有的
出口选择、VLAN、隔离和过滤逻辑。

`/sys/module/zx279128s_eth/parameters/idm_rx_page_pool` 默认是 `N`，可运行时切换。
新设置从下一次补环开始作用。每个描述符独立记录缓冲来源，切换后旧缓冲按原方式回收。
测 `N → Y → N` 时，每次切换后先让 IDM 接收至少一圈（2048 包），以 debugfs 的
`rx_pool_available`、`rx_pool_packets` 和 `rx_pool_fallback` 确认实际使用情况。
固定 IDM 中断合并为 `0`、MT7916 批量回收为 `N`，用相同速率、相近 IDM 命中率的
5 GHz 下行对比双核 CPU、IDM NAPI、重传和延迟。用大文件下载的 SHA-256 和 IDM
`rx_bad_len`、`rx_nomem` 检查数据完整性与补环错误。

## RC9 公网测试基线

RC9 默认采用 RC7 公网测速的基线，IDM 中断合并为 `0`，页池和 MT7916 软件批量回收
均为 `N`。RC7 在此配置下测到 710 Mbps／双核平均 CPU 59.8%，另一个 745 Mbps 窗口为
63.9%。RC5 的 `200` 在约 952 Mbps 的一次同速率对照中少用 2.1 个百分点，可在 RC9
用运行时开关复测。ZMesh 默认关闭，测速基线应先在此状态下采集。

## RC15 双 HIF

E2631 启动时先绑定 `14c3:790a`，再绑定 `14c3:7906`。两条 HIF 配对成功后，启用
5 GHz 的 PCIe1 TX19 队列与对应路由位。单 HIF 对照可在设备上创建
`/etc/e2631-wifi-single-hif` 后重启。删除该文件后重启可再次试验双 HIF。
开机检测到上一轮双 HIF 初始化中断时，本次开机改用单 HIF。

## 无线中继与硬件卸载

V1.9.4 的 PPE/IDM 主要加速符合条件的 IPv4 **有线 WAN → 无线 AP** 转发。从无线客户端
回到有线侧的流量中，只有命中已安装流表的纯 TCP ACK 和部分 UDP 能走 IDM 注入路径。
无线 STA 回程到本机 AP 的桥接转发走 Linux 网桥和 CPU。双 HIF 调整无线发送队列的
PCIe 路径，未增加 STA 到 AP 的硬件转发。

同一 5 GHz 信道做回程和接入时，同一份数据要在该信道上分别接收和重发。CPU 软件转发
也可能成为瓶颈，现有报告还无法量化两者各自的影响。无线中继吞吐优化暂缓。
[Issue #20](https://github.com/Zlion-Y/zte-e2631-openwrt/issues/20)
