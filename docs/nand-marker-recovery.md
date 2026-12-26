# E2631 NAND 坏块检测和恢复

公开版 v1.9.0 默认在首启自动格式化 47 MiB `userdata`。发生 NAND 读写错误时，
`ubiformat` 和 UBI 都可能写入持久坏块标记。v1.9.0 的 `e2631-fwslot` 在写槽失败后
也会尝试标坏，并用下一块重试同一段镜像。遇到固定偏移的内核、根文件系统或版本头，
跳块后可能导致 OpenWrt 启动失败。Flash 型号、固件路径和底层错误都会影响是否触发。

本机曾在 `userdata` 看到 303 个标记。其中一个标记块在离线擦除后通过了 128 KiB
写入和回读。其他设备的标记需要逐台判断。即使标记字节同为 `00 00`，单次扫描也无法
确认它是出厂坏块、磨损坏块还是软件误标。

## OpenWrt SSH 和原厂 Telnet 共用一个检测程序

新版 OpenWrt 自带静态 ARM 工具 `e2631-nand-audit`。旧版或原厂可通过已有的管理方式
把同一程序传入 `/tmp`，使用扫描和备份功能。程序依赖当前系统的 MTD 驱动。

```sh
chmod 700 /tmp/e2631-nand-audit
/tmp/e2631-nand-audit --scan
```

OpenWrt 依据 `slot0`、`slot1`、`userdata` 及 sysfs 起始地址核对分区。原厂路径使用
`mtd0` 的 `Whole flash` 视图并核对几何。扫描三段区域，分别报告内核识别的标记以及
头两页 OOB 的前两个字节及末页的首字节。OOB 字节只能作为线索，芯片的正确标记位置和原厂判法仍需核对。
芯片仅支持片内 ECC 访问时，扫描尝试读取可见 OOB，并报告 `oob_mode=ecc-visible`。无法读取时，用串口 U-Boot 的
`nand info`、`nand bad` 和 `nand dump.oob` 交叉核对。程序退出码 `0` 表示扫描完成，
`2` 表示输入、几何或读取有问题。核对各区域的 `kernel_marked` 和 `raw_candidates` 或 `visible_candidates`。

## 离线重建 47 MiB userdata

新版 OpenWrt 只提供一个手动修复入口。工具会清空整个 47 MiB userdata，包含该区的
配置、插件和文件。先把可读内容备份到电脑。确认 `grep ' /overlay ' /proc/mounts` 显示
可写的内置 JFFS2。如果仍在使用 UBIFS，先从内置 JFFS2 启动，再运行命令。

在交互式 SSH 终端执行：

```sh
/sbin/e2631-userdata-init --rebuild
```

按提示输入 `ERASE_USERDATA_PARTITION`。程序核对分区名称、范围和占用状态，尝试分离
空闲的 userdata UBI，然后关闭内置 overlay 的自动采用和 extroot，防止中断后启动半成品卷。

- 依次验收 376 个擦除块，包括已有坏块标记的块。每次验收擦除、写入整块测试图样、
  逐页回读比较，最后清空并读回数据和 OOB（仅支持片内 ECC 的芯片检查驱动可见 OOB）。
- 第一次发生块级擦写、回读或不可纠 ECC 错误时，换用互补图样再验收一次。两次失败
  才隔离，固件会确认持久标记可读。验收通过的块可重新用于 UBI。
- 完成全区验收后，让 UBI 在通过验收的空白块上建立新卷，校验挂载并迁移当前内置
  JFFS2 的配置。看到 `DONE` 后重启，用 `grep ' /overlay ' /proc/mounts` 和
  `ubinfo -a` 核对挂载及坏块数，再恢复所需的备份文件。

若隔离标记无法确认、遇到控制器错误，或剩余好块不足以创建卷，工具停在内置 JFFS2，
保留本次结果。永久失败块无法保证擦净。已经开始擦写后中断，仍须从内置 JFFS2 启动并
重新完成整个流程。该操作只接受 0x03f00000–0x06dfffff 的 userdata，不处理固件槽。

原厂系统、旧版 OpenWrt 和只读 Denali RAM 镜像可用于采集诊断信息。重建需要带新版
验收驱动的 OpenWrt 和可写的内置 JFFS2。
