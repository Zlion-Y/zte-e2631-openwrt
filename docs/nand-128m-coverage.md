# E2631 128 MiB SPI-NAND 覆盖

这份清单以中兴 E2631 原厂 8B8 内核的 SPI-NAND 表为范围，共 29 个 128 MiB 条目。原厂表统一记录 2048 B 页、128 KiB 擦除块和 64 B OOB。驱动使用完整 ID、READ ID 序列和对应芯片的公开参数。表中的 OOB 是 Linux 驱动配置。实际板载电压、启动器识别和 47 MiB UBIFS 稳定性须在 E2631 上按批次验证。

原厂另有 Denali 并行 NAND 路径。公开拆机记录里有搭载 128 MiB 并行 NAND 的 E2631。v1.9.2-rc4 内置两路控制器，启动时按原厂选择位启用其中一路。相关证据及并行 NAND 参数表见 [并行 NAND](nand-parallel-coverage.md)。

| 原厂 ID | 原厂名称 | 候选驱动匹配或待核查项 |
| --- | --- | --- |
| `c8:d1` | GD5F1GQ4U | 基线匹配 GD5F1GQ4UExxG，128 B OOB。核对实物后缀和 OOB。 |
| `c8:c1` | GD5F1GQ4R | 基线匹配 GD5F1GQ4RExxG，128 B OOB。核对实物后缀和供电。 |
| `c8:51` | GD5F1GQ5UEYIGY | 基线匹配 GD5F1GQ5UExxG，128 B OOB。ESMT 另有带续字节的同前缀型号。 |
| `c8:91` | GD5F1GM7UEYIGY | 128 B OOB。候选优先匹配带扩展 ID 的 GM9，使用普通页读及其 ECC 状态解码。 |
| `c8:21` | ESMT F50L1G41A | 基线同前缀匹配 GD5F1GQ5RExxH。两种型号需要可区分的完整 ID 或板级证据，暂缓宣称适配。 |
| `ef:aa:21` | W25N01GV | 基线匹配 W25N01GV，64 B OOB。 |
| `ef:ae:21` | W25N01GV | 基线按完整 ID 匹配 W25N01KV，96 B OOB。候选加入扫描和原始备份支持。 |
| `98:c2` | TC58CVG0S3HRAIG | 基线匹配，128 B OOB。 |
| `98:e2` | TC58CVG0S3HRAIJ | 基线匹配，128 B OOB。 |
| `e5:71` | DS35Q1GA | 基线匹配，64 B OOB。 |
| `e5:21` | DS35M1GA | 基线匹配，64 B OOB，1.8 V。核对实机供电。 |
| `e5:f1` | DS35Q1GB | 基线匹配，128 B OOB。 |
| `a1:e1` | PN26G01A | 基线匹配，128 B OOB。 |
| `0b:e1` | XT26G01A | 基线匹配，64 B OOB。 |
| `0b:11` | XT26G01C | 新增 Rev A1.0 手册配置，128 B OOB 和四位 ECC 状态。 |
| `ba:71` | ZD35Q1GAIBR | 新增 Zetta profile，64 B OOB，读取首、次页标记。 |
| `a1:d1` | FM25G01B | 基线匹配，128 B OOB。 |
| `a1:e4` | FM25S01A | 基线匹配，64 B OOB。 |
| `c2:12` | MX35LF1GE4AB | 基线匹配，64 B OOB。 |
| `2c:14` | MT29F1G01ABAFDWB | 基线匹配 MT29F1G01ABAFD，128 B OOB。 |
| `c8:01` | F50L1G41LB | 基线已有独立 ESMT 表，完整匹配 `c8:01:7f:7f:7f`，64 B OOB。 |
| `d5:11` | EM73C044SNB | 新增 OpenWrt One 使用的 profile，128 B OOB。E2631 的 OOB 需现场交叉验证。 |
| `c9:21` | HYF1GQ4UDACAE | 基线匹配，64 B OOB。 |
| `c9:51` | HYF1GQ4UAACAE | [MediaTek 表](https://git-03.infra.openwrt.org/openwrt/staging/mkresin/tree/package/boot/uboot-mediatek/patches/000-mtk-14-drivers-mtd-add-support-for-MediaTek-SPI-NAND-flash-.patch)记录 128 B OOB，其控制器自行做 ECC。片内 ECC 与备用区布局仍待确认。 |
| `cd:a1` | FS35ND01G-D1F1QWHI100 | 缺少完整 ID、READ ID 序列与 ECC/OOB 规格，暂缓启用。 |
| `cd:ea` | FS35ND01G-S1Y2QWFI100 | 新增 Linux MTD 的 `cd:ea:11` profile，64 B OOB，无 QE 设置。核对原厂样机后缀。 |
| `cd:71` | F35SQA001G | 基线匹配 `cd:71:71`，64 B OOB。保留基线缓存复位、`0xb0` ECC 控制和不可纠错报告。 |
| `c9:a1` | HYF1GQ4UPACAE | 新增 v1.1 手册配置，128 B OOB，读取首、次页标记。 |
| `01:15` | HYF1GQ4UTACAE | 基线映射到 SkyHigh S35ML01G301，64 B OOB。候选增加整页缓存复位及首、次、末页标记检查。 |

RC4 默认在新装首启初始化空白 `userdata` 或复用已验证的 UBIFS 卷，失败时使用内置 overlay。批次验证应记录启动日志里的 READ ID、MTD 几何、双槽验证、`e2631-nand-audit --scan` 和同设备的 U-Boot 标记。损坏的卷可先备份后用 `e2631-userdata-init --rebuild` 执行全区离线验收，包括有旧标记的块。两次失败的块确认隔离后继续，全部验收完才建立新卷。运行时页写回读可在样机上用 SPI-NAND 模块参数 `e2631_verify_userdata` 启用。

跨批次验收至少记录冷／热启动、两槽 CRC、物理块标记和位置、配置持久性、多轮 UBIFS 读回、垃圾回收，及 47 MiB 分区的实际好块余量。一个批次的启动或读写记录不能作为另一批次的验收结果。

资料来源包括 [中兴仓库硬件记录](known-issues.md#spi-nand-part-coverage)、[SkyHigh G3 手册 §8.2](https://www.skyhighmemory.com/download/SPI_S35ML01_04G3_002_19205.pdf#page=49)、[PR #21](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/21)、[FORESEE Linux MTD 提交](https://lkml.rescloud.iu.edu/2612.0/17294.html)、[FORESEE QE 修正](https://lkml.iu.edu/2612.1/10258.html)、[OpenWrt One EM73C044SNB](https://hex.pm/packages/nerves_system_openwrt_one/0.5.1/files/patches/linux/0012-mtd-spinand-add-Etron-driver.patch)、[XT26G01C 手册](https://atta.szlcsc.com/upload/public/pdf/source/20210726/E1F3CA5F5E6372C8AA42D775D791BFCD.pdf)、[ZD35Q1GA 手册](https://datasheet.lcsc.com/datasheet/pdf/773d28efd71c39afc1eeb1cf515b6ad7.pdf?productCode=C2986353) 和 [HYF1GQ4UPACAE v1.1 手册](https://www.scribd.com/document/985844345/HYF1GQ4UPACAE-Datasheet-v1-1)。
