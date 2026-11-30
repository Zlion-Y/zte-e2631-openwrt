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
