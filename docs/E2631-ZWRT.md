# E2631 ZWRT / Linux 7.3.10

本树从 fxfall/ZWRT next@b3bbdd69ff3f9d1de95e8ab4d20d217a054fbe67
建立独立的 E2631 产品分支。采用 ZWRT 的 Linux 7.3.10 构建系统、
通用补丁和同 SoC 布线参考。板级设备树、网口、无线、升级和存储
源自 OP V1.9.4 的设备适配。

## SoC 与设备

- zx279128/generic 的内核包含同 SoC 的时钟、GPIO、SMP、MDIO、
  PCIe、PPE 等公共驱动。
- E2631 的四口、PHY、MAC、双 HIF、Gen1 链路限制、分区和启动参数
  由 E2631 的设备树和配方描述。
- PPE 和 IDM 共享设备树里的 24 MiB DMA 保留区。区域保留页映射，
  用于维持 ARM PPE 接收路径的 cacheable alias。其他设备独立管理
  各自的 DMA 内存。
- SoC 温度由 thermal/hwmon 提供。CPU 总占用和每核占用可从
  /proc/stat 的两次采样计算，负载平均值可从 /proc/loadavg 获取。
- 删除了本 target 中 Z500 的设备 profile、启动 shim 及三口探测
  分支。板级设备树用独立的 uImage 配方附加到 SoC 内核。
- 默认是 ARM Cortex-A9 软浮点 ABI，在新内核下重新编译工具和驱动。
- 片上 SPI-NAND、FORESEE/SkyHigh、并行 Denali 是分开的验收项。
  RAM 诊断版的设备树将闪存窗口设为只读。持久化产物单独使用
  可写槽位和 userdata 的设备树，刷写和恢复等待真机验收。

版本名沿用 ZWRT 的 25.12-SNAPSHOT 和 Git 构建号。E2631 通过
设备 profile 及镜像文件名末尾的机型标识辨认。

## 标准构建

Linux 或 WSL 原生文件系统中，以普通用户运行下列步骤。

~~~sh
./scripts/feeds update -a
./scripts/feeds install -a
scripts/configure-firmware.py
make download
make -j"$(nproc)"
~~~

device profile 为 zx279128/generic/zte_zxhn-e2631。可使用
make menuconfig，或用以下最小配置运行 make defconfig。

~~~text
CONFIG_TARGET_zx279128=y
CONFIG_TARGET_zx279128_generic=y
CONFIG_TARGET_zx279128_generic_DEVICE_zte_zxhn-e2631=y
~~~

如需交付组件，向导出脚本传入同一次构建的原生升级包和 RAM
镜像。脚本校验两者，输出持久化内核、SquashFS、RAM 镜像、
原生升级包、槽位预算、构建版本和 SHA-256 清单。

构建默认预留 64 个 JFFS2 擦除块（8 MiB）。通过
`make E2631_OVERLAY_BLOCKS=<块数>` 调整，最少 32 块（4 MiB）。
同一构建的组件和原生升级包共用这个预算。

~~~sh
python3 scripts/package-e2631-slot26-components.py \
  --sysupgrade /path/to/e2631-squashfs-sysupgrade.tar \
  --initramfs /path/to/e2631-initramfs.uImage \
  --output /path/to/e2631-slot26-components
~~~

## 界面

默认采用 ZWRT 的 Design 与 Bootstrap 主题、LuCI 标准管理菜单和
状态页。ZMesh 随镜像交付。系统菜单的「切回原厂系统」是 E2631
专属入口，通过现有槽位校验证明对侧是完整原厂槽后才切换。
RAM 预览只显示该入口的状态。其他 LuCI 插件从自定义构建选择。
面板灯在正常启动时快闪红色，启动后断网红色常亮、在线绿色常亮，
WPS 或 Mesh 配对绿色闪烁，可识别的弱无线 Mesh 回程蓝色常亮，
ZWRT 升级时三色同闪。弱信号使用 ZMesh 当前的 5 GHz RSSI 门限。

## 插件

在自己的 fork 添加 package/ 下的源码包或固定 commit 的 feed。
在 .github/firmware 下写 CONFIG_PACKAGE_NAME=y/m/n 配方。y 为内置，
m 为独立 APK，n 为取消选择。本地向 scripts/configure-firmware.py
传入 --packages-file，或使用 --add-packages 和 --remove-packages
调整默认集合。GitHub Actions 配方在 .github/deferred-workflows/。

E2631 固件内置中文 HomeProxy。在 LuCI 的「服务 → HomeProxy →
安装核心」上传随固件提供的 sing-box 精简版 APK。等待状态显示安装成功，
再到「节点设置」添加节点。安装使用独立的 userdata UBIFS 卷，核心位于
`/mnt/userdata/sing-box/sing-box`。安装期间路由器继续正常转发。
需要确认 userdata 已以读写模式挂载。精简版保留 gVisor、QUIC 和 uTLS，
可在 TUN 中选择 System、gVisor 或 Mixed。需要 WireGuard、Tailscale 或
Clash API 时可选页面链接的全功能版，并为核心的临时写入预留空间。

## 原厂首装

首装以完整的 E2631 原厂系统为起点。已经安装 OP 的设备先备份
配置和所需数据，再用现有 OP 的「切回原厂系统」进入完整原厂槽。
如果原厂槽不可用，先按厂商提供的恢复流程恢复原厂系统。

首装走原厂网页，使用与设备匹配且原厂接受的安装包。原厂负责
跳坏块、槽边界检查和失败恢复。封装使用导出组件对应的
`slot-budget.json`，正文长度取 `slot_body_bytes`，保留原厂约定
的 4 MiB 内核窗口。OP 和旧版 ZWRT 一律先切回完整原厂，无需
过渡镜像。

已安装可变槽位 ZWRT 的设备导出配置后，使用 `sysupgrade -T -n`
预检，随后用 `sysupgrade -n` 干净升级。首装槽可以保留原厂版号，
新版按运行槽布局标识和完整载荷识别，直接接受后续同布局版本。

已安装支持保留设置的版本时，可用 `sysupgrade -T` 预检，
再用 `sysupgrade` 升级，或在 LuCI 勾选「保留设置」。
升级器把标准配置备份写入新镜像的 JFFS2 可写区，回读通过后提交
槽头。首次启动沿用 OpenWrt 的配置恢复流程。仍建议在升级前导出
一份外部备份。已发布的 r2 及更旧版没有这条写入路径，从这些版本
迁移时先导出配置，干净升级后再恢复。独立的 `userdata` 不参与
配置备份写入。

## 128 MiB NAND

同一个镜像按 SoC 的 `bootsel` 选择 SPI-NAND 或 Denali 并行 NAND。
两条路径共用 A/B 与 userdata 分区，主线 Linux MTD 负责芯片识别、
读写和坏块扫描。板级驱动按原厂的控制器及 OOB 用法适配。

SPI-NAND 对照 8B8 的 29 个 128 MiB 条目。海扬 `c9:51` 和 FORESEE
`cd:a1` 使用原厂的带地址 READ ID、片内 ECC 状态判定和 64 B 可见
OOB。`cd:a1` 的片内 ECC 通过 `0x90` 的 bit 4 开关。两颗只向 MTD
公开原厂实际标为可用的 OOB 区间。

并行 NAND 使用 Denali 主机 BCH 4 bit/512 B，保留 2 B 坏块标记。
8B8 原厂内核也以这些值初始化当前核查的 128 MiB 相关条目。内核按
ONFI、JEDEC 和扩展 ID 识别，以 128 MiB、x8、2 KiB 页、64 B OOB
及 128 KiB 擦除块为挂载条件。Winbond W29N01GV、Zentel A5U1GA31ATS、
Fidelix FMND1GXXX3D 和 FORESEE FSNS8A001G 同时检查首、次页坏块标记。

型号进入驱动表后，分别用同一块板确认冷启动、ECC 及 OOB 读回、坏块
位置、A/B 回退和 userdata 持久性。并行 NAND 与两个新增 SPI 料号的
刷机和回退验收仍待实机复测。

## 验收

构建同时产出 initramfs.uImage 和 squashfs-sysupgrade.tar。
scripts/check-e2631-ram-image.py 检查 uImage、DTB、闪存分区权限
及持久化镜像预算。RAM 镜像用来做有线、路由、无线和只读 NAND
验证。U-Boot 用 TFTP 将 initramfs.uImage 下载到 0x42800000，
随后在同一地址执行 bootm。镜像在解压前停止 U-Boot 留下的以太网
DMA，然后从 0x40008000 启动 Linux，保留完整的 256 MiB DDR
地址范围。sysupgrade.tar 用于已安装的 E2631 ZWRT。

物理槽各 28 MiB。逻辑占用为 4 MiB 内核窗口、按 128 KiB
向上对齐的 SquashFS、JFFS2 预算和一个版本头块之和，上限
26 MiB。占满上限时需要 208 个好块，留 2 MiB 给 16 个坏块。
容量较小的镜像按实际所需好块检查，刚好够可以升级。
正文写入和回读校验通过后才提交版本头。

可变槽位内核校验版本头、内核和 SquashFS，并通过只读块设备
按好块顺序挂载 SquashFS。无法重现槽位映射时停止选择根分区。
JFFS2 仍直接访问实际 SquashFS 尾部与版本头之间的物理窗口。
该映射适用于刷写时已有的坏块；载荷区后来新增坏块时需要重新
刷写。原地升级保护对侧完整原厂槽。
内置 JFFS2 始终是系统的持久化可写层。47 MiB userdata 独立。
系统完成启动后，健康的
47 MiB userdata UBIFS 可挂载到 /mnt/userdata。空白分区可自动
初始化，已存在的卷经过识别、长度与 UBIFS 检查才尝试挂载。
初始化或挂载失败时，系统仍使用内置 JFFS2。已有 OP 卷的数据
作为普通文件保留。保留 e2631-userdata-init --plan、--mount、
--unmount 和 --rebuild，以及 e2631-userdata-status、
首启只读诊断 e2631-userdata-firstboot 和
e2631-nand-audit --scan 检查入口。--rebuild 从内置系统运行，
需交互确认清空 47 MiB，然后逐块复检、隔离坏块并重建 UBIFS。
FORESEE 样机已验证 ZWRT 原地升级，扩容和独立 userdata 使用
本轮候选做验证。

E2631 默认允许 32768 条软件连接跟踪，使用 16384 个哈希桶。
这个参数与 PPE 硬件流表大小独立。

实机已验证切回原厂和 SR7010 有线 ZMesh 入网，并在 FORESEE cd:71
和 SkyHigh 01:15 样机验证 47 MiB 数据卷。2.4 GHz 速率与延迟、其他
SPI-NAND 批次及 Denali 实机仍待覆盖。各构建及验收范围见发布说明。

另有一台电信 E1630 的 [6B3 网页首装 r4 记录](flashing/e1630-r4-first-boot.md)。
该机的 NAND 型号与接口未知，不能据此确认并行 NAND 已通过验收。
