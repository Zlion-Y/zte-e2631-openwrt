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

如需交付独立组件，向导出脚本传入同一次构建的 26 MiB 原生
升级包和 RAM 镜像。脚本校验两者，输出持久化内核、SquashFS、
RAM 镜像、槽位预算、构建版本和 SHA-256 清单。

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
RAM 预览只显示该入口的状态。其他 LuCI 插件从自定义构建选择。LAN、时区、防火墙、IPv6、无线配置和 LED 状态使用 ZWRT 默认流程。

## 插件

在自己的 fork 添加 package/ 下的源码包或固定 commit 的 feed。
在 .github/firmware 下写 CONFIG_PACKAGE_NAME=y/m/n 配方。y 为内置，
m 为独立 APK，n 为取消选择。本地向 scripts/configure-firmware.py
传入 --packages-file，或使用 --add-packages 和 --remove-packages
调整默认集合。GitHub Actions 配方在 .github/deferred-workflows/。

## 原厂首装

首装以完整的 E2631 原厂系统为起点。已经安装 OP 的设备先备份
配置和所需数据，再用现有 OP 的「切回原厂系统」进入完整原厂槽。
如果原厂槽不可用，先按厂商提供的恢复流程恢复原厂系统。

首装镜像与 ZWRT 的 sysupgrade.tar 是不同交付物。原厂首装须有
厂商支持的安装入口和匹配当前设备的签发镜像，目前首装产物仍待
确认。原厂升级入口在擦除前必须执行 26 MiB 坏块预检。
`e2631-fwslot slot26-check-target` 可在原厂系统上以只读方式
确认运行槽与目标槽，并用原厂内核的坏块视图检查目标槽容量。
原厂网页自身不会调用这条命令。

已经安装 ZWRT 的设备在更新前导出配置。尚未支持 `--26m`
的 27 MiB 版本先用 `sysupgrade-27m.tar` 更新槽位工具，
重启后再使用 `sysupgrade.tar` 和 `sysupgrade -n` 迁移到 26 MiB。
运行槽仍带原厂显示版本时，先按下文用同构建镜像恢复槽身份。

## 验收

构建同时产出 initramfs.uImage 和 squashfs-sysupgrade.tar。
scripts/check-e2631-ram-image.py 检查 uImage、DTB、闪存分区权限
及持久化镜像预算。RAM 镜像用来做有线、路由、无线和只读 NAND
验证。U-Boot 用 TFTP 将 initramfs.uImage 下载到 0x42800000，
随后在同一地址执行 bootm。镜像在解压前停止 U-Boot 留下的以太网
DMA，然后从 0x40008000 启动 Linux，保留完整的 256 MiB DDR
地址范围。sysupgrade.tar 用于已安装的 E2631 ZWRT。

物理槽各 28 MiB。默认 26 MiB 布局包含 207 个正文好块，
以及正文后的一个 128 KiB 版本头块。正文为 25.875 MiB，
起始 4 MiB 存放启动标记和内核，其后存放 SquashFS 与内置
JFFS2。完整保留 2 MiB，最多跳过 16 个 128 KiB 坏块。
版本头块的槽内物理起始地址从 `+0x019e0000` 到 `+0x01be0000`。
升级前检查容量，正文回读校验通过后才提交版本头。

26 MiB 内核校验版本头、内核和 SquashFS，并通过只读块设备
按好块顺序挂载 SquashFS。无法重现槽位映射时停止选择根分区。
JFFS2 仍直接访问实际 SquashFS 尾部与版本头之间的物理窗口。
该映射适用于刷写时已有的坏块；载荷区后来新增坏块时需要重新
刷写。旧 21/27 MiB 内核使用原有物理布局。

若运行槽带原厂显示版本，先备份配置，再用同构建、同布局的原生
升级包重装一次。同版恢复需逐字节匹配已安装的 uImage 和 SquashFS。
常规升级和同版恢复均保护对侧完整原厂槽。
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
