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
  当前 RAM 诊断版的设备树将闪存窗口设为只读。47 MiB 数据恢复
  以及持久化路径随独立的真机验收放行。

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

## 界面

默认采用 ZWRT 的 Design 与 Bootstrap 主题、LuCI 标准管理菜单和
状态页。ZMesh 随镜像交付。系统菜单的「切回原厂系统」是 E2631
专属入口，通过现有槽位校验证明对侧是完整原厂槽后才切换。
RAM 预览只显示该入口的状态。其他 LuCI 插件从自定义构建选择。LAN、时区、防火墙、IPv6、无线配置和 LED 状态使用 ZWRT 默认流程。

## 插件

在自己的 fork 添加 package/ 下的源码包或固定 commit 的 feed。
在 .github/firmware 下写 CONFIG_PACKAGE_NAME=y/m/n 配方。y 为内置，
m 为独立 APK，n 为取消选择。Actions 选择 Build firmware，并填
packages_file，或用 add_packages 和 remove_packages 调整默认集合。
本地可向 scripts/configure-firmware.py 传相同参数。产物在 Actions
运行附件中下载，附最终配置、来源、构建记录和哈希。

## 验收

scripts/check-e2631-ram-image.py 核对 RAM 镜像的头、校验值及 E2631
DTB。scripts/check-e2631-slot-fit.py 核对未来持久化组件的 4 MiB 内核
预算和内置 overlay 余量。Linux 7.3.10 成功链接和可在真机内存启动
属于两个不同的验收阶段。完成真机启动前，当前配方只交付内存测试件。
