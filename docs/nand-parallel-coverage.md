# E2631 原厂并行 NAND 路径

公开的 ZXHN E2631 拆机记录展示了 ZX279128R 和标为 `S34ML01G200TFI00` 的 128 MiB 闪存。S34ML01G2 是 ONFI 并行 NAND，x8 版本的 READ ID 是 `01:f1:80:1d`。它每页有 2048 B 数据和 64 B OOB，每擦除块 64 页，需要主机 ECC。 [E2631 拆机](https://www.asussmart.com/smart/1248.html) · [SkyHigh ML-2](https://www.skyhighmemory.com/product/ml2.html) · [S34ML01G2 手册表 11](https://www.skyhighmemory.com/download/ONFI_S34ML01G2_02_04_Page_2KB_002_00499.pdf#page=26)

从中兴 8B8 内核取出的配置同时启用了 `CONFIG_MTD_NAND_ZTE_DENALI` 和 `CONFIG_MTD_NAND_ZTE_SPIFC`。附带 DTB 的 `nand@00d80000`（`denali,denali-nand-dt`）和 `spifc@94406000`（`zte,ZX279127-spifc`）都标为 `okay`。原厂驱动再按启动模式选择控制器。ARM 反汇编显示 `denali_dt_probe`（`0xc024195c`）要求 `bootsel=1`，`zte_spifc_dt_probe`（`0xc0241b84`）要求 `bootsel=3`。通用识别流程 `nand_scan_ident` 同样按模式选择 `nand_flash_ids` 或 `nand_flash_ids_spi`。 [仓库现有 SPI 批次启动记录](01-情报汇总与事实核验-2026-10-13.md)

## 原厂 Denali 参数记录

`zx_nand_init`（`0xc0243a98`）在 `0xc0480064` 起按四字节 READ ID 查 30 条定长控制器参数。下表列出参数中每页 2048 B、每块 64 页且块数字段为 1024 的条目，以及名称和容量字段需特别核对的两项。控制器参数表与通用 `nand_flash_ids` 的职责不同。收录意味着原厂平台有对应匹配项，实际 E2631 用料须由板上芯片及启动日志确认。

| READ ID | 原厂参数表名称 | 块数字段 |
| --- | --- | ---: |
| `01:f1:80:1d` | S34ML01G200TF100 | 2048，手册是 1024 |
| `ad:f1:80:1d` | Hynix HY27U1G6F2C1R | 1024 |
| `c2:f1:80:1d` | MX30LF1G08AA-TI | 1024 |
| `ef:f1:80:95` | Winbond W29N01GVSIAA | 1024 |
| `2c:f1:80:95` | MT29F1G08ABAEAWP | 1024 |
| `98:f1:80:15` | TC58BVG0S3HTA00 | 1024 |
| `c8:d1:80:95` | ESMT F59L1G81MA | 1024 |
| `92:f1:80:95` | Zentel A5U1GA31ATS | 1024 |
| `c2:f1:80:95` | MX30LF1G18AC | 1024 |
| `f8:f1:80:95` | FMND1GXXX3D | 1024 |
| `ec:f1:00:95` | K9F1G08U0F | 1024 |
| `ad:f1:00:1d` | Hynix H27U1G8F2B | 1024 |
| `20:f1:00:1d` | Numonyx NAND01GW3B2C | 2048，需确认型号及用途 |
| `ad:a1:00:15` | Hynix H8BCS0PE0MBR | 1024 |
| `cd:f1:00:95` | FSNS8A001G | 1024 |
| `01:f1:00:1d` | HYN1G08UKTCA1 | 1024 |

## OpenWrt 适用范围

v1.9.2-rc3 的内核和根文件系统同时支持两种 NAND。OP 侧升级包使用 `OpenWrt v1.9.2-rc3` 版本头，原厂升级页测试包使用 `V1.0.0.8B8.8000` 版本头。设备树默认禁用两个 NAND 控制器。内核在平台设备枚举前读取物理寄存器 `0x94000040` 的 `[7:6]`，值为 `1` 时按原厂流程清零 `0x94200008` 并启用 Denali，值为 `3` 时启用 SPIFC。其他值保留两路禁用。

原厂 8B8 的两个驱动向 MTD 注册同一个 `pt_info`。RC3 同样让两路共用一份 OpenWrt A/B 分区表、`tag` 分区的 MAC NVMEM 和 47 MiB `userdata` 分区。并行路径沿用引导器时序，使用 indexed I/O、32 位 DMA、4 bit/512 B 主机 ECC 和 2 B OOB 标记保留，匹配 128 MiB x8、2 KiB 页、64 B OOB、128 KiB 擦除块后注册。它扫描已有 OOB 坏块标记，仅在 `userdata` 范围允许把新坏块加入 RAM 中的坏块表。新版的 SPI 和 Denali 路径共用全区离线重建入口，按块验收并跳过两次失败且确认隔离的块。RC4 沿用两路驱动，并默认在首启采用 `userdata`。

离线验证确认两个封包的内核与根文件系统字节一致。成品 DTB 校验了两路控制器的引用和共享分区，主机测试模拟了四种启动选择值和 Denali RAM 坏块表边界。并行批次的 ECC 读回、原始 OOB、坏块地址及 cspboot A/B 切换仍待实机核对。

### RAM 诊断镜像

`bash wsl/build-denali-probe.sh` 从已构建的 E2631 内核复制一棵独立的构建树，输出 `e2631-denali-read-id-ram.uImage`。镜像有独立的 DT 和 initramfs，使用仓库 RAM 启动镜像的装载地址。串口是唯一交互通道，镜像没有可挂载的 NAND 数据卷。

诊断驱动先确认启动选择位为并行模式，并检查原厂并行路径清零的 pinmux 字。控制器为 indexed 接口时，发送普通 NAND READ ID，重复读取四字节 ID，再读 ONFI 签名和控制器当前的时序、ECC、页和 OOB 参数。它保留引导器的时钟与时序设置。遇到其他启动模式、pinmux 不符、控制器配置不符或 ID 不稳定时报告诊断结果。镜像只包含 RAM 引导用途，未做 E2631 并行批次实测。

识别设备可先保留原厂串口开机日志、`/proc/cmdline`、`/proc/mtd` 和含 `bootsel`、`denali`、`spifc`、`ID of nandflash` 的内核日志。
