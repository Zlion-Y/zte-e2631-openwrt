# 快速转发模块的真机验证手册（2026-12-04）

配套模块：`zx279128s-aclfast`（ACL 写）、`zx279128s-adm`（ADM 读写）、
`zx279128s-qosdump`（SCH/QMG/RED/组播只读）。
三个都是 `CONFIG_ZX_*=n` 默认关闭，只有显式 `insmod` 才生效。

> 本文只描述**在已经具备串口或可刷机条件时**怎么验证；它不构成“可以直接上生产”的许可。
> 没有串口时不要执行第 3 步。

## 0. 前置

1. 确认两个槽都完整、手上有可回刷的原厂包。
2. 记下当前 `dmesg` 与 `/proc/zx-qosdump` 之外的任何基线（如果之前 dump 过）。
3. 所有命令在串口会话里执行，不要只靠 SSH——ACL 写错会静默丢包，SSH 会断。

## 1. 只读基线（无风险）

```sh
insmod /lib/modules/*/zx279128s-qosdump.ko base_addr=0x92000000
cat /proc/zx-qosdump
```

对照 `re/ffe/tm-ko-acl-fastl3.md` §18 的静态基线逐项记录：

| 项 | 静态基线 | 真机值 | 一致？ |
|---|---|---|---|
| SCH `0x0D5000` sp_mask | 应为 0x3FF | | |
| SCH `0x0D5002` dwrr 位 | 1 | | |
| SCH `0x0D50D0..` 41 个队列 | — | 全部记录 | |
| QMG `0x0D3000` up/dn | 80 / 8096 | | |
| RED `0x0D1001` cfg | 0 | | |
| RED `0x0D1005` 门限 | — | 记录 | |
| MC6 窗口 | — | 全部记录 | |

这一步做完，QoS 就已经有真机基线了，不需要改任何东西。

## 2. ADM 读写自检（低风险）

ADM 是唯一有读回路径的块，先验证“写的和读的一致”：

```sh
insmod /lib/modules/*/zx279128s-adm.ko enable=1 base_addr=0x92000000
echo read 0 0  > /proc/zx-adm      # 先记录原值
echo read 1 0  > /proc/zx-adm
echo cmd 0 0 0 > /proc/zx-adm      # 可选：只发命令不写数据
```

判定标准：`read` 能稳定返回四个字、且重复读结果一致。如果返回全 0 或全 F，
说明间接窗口的选通方式与反汇编不一致，**立即停止**，不要进入第 3 步。

只有在上一步正常时，才做写入回环：

```sh
echo write 31 0 0x12345678 0x9abcdef0 0x11111111 0x22222222 > /proc/zx-adm
echo read  31 0 > /proc/zx-adm     # 期望读回同样四个字
```

桶 31 通常是空闲尾部槽位；仍建议先备份原值，验证后写回。

## 3. ACL 写入（高风险，必须串口）

仅在前两步都通过后执行，且**只写尾部槽位 519**：

```sh
insmod /lib/modules/*/zx279128s-aclfast.ko enable=1 base_addr=0x92000000
echo status > /proc/zx-aclfast
echo write 519 <120 个 hex 字符> > /proc/zx-aclfast
```

观察：

- `status` 前后 `0x0E3006` bit0 是否按预期跳变；
- 目标流量是否被错误命中（表项内容不确定时，宁可写成全 0 做“空表项”测试）；
- 串口有没有 lockup / watchdog。

**回滚**：ACL 表项不持久，断电重启即恢复；如果串口还在，也可以再写一条
全 0 表项覆盖。没有串口时不要执行本步。

## 4. 不要做的事

- 不要写 SCH/QMG：它们没有读回，且参数互相耦合（SP/权重/RAM 门限），
  验证不了就不能改。
- 不要在 PPPoE 线路上开 ACL：`+8` 之后超 MTU 的包会被对端丢，无法区分是
  ACL 错还是 MTU 问题（见 §2.1）。
- 不要把 `enable=1` 写进任何启动脚本。

## 5. 记录模板

| 步骤 | 命令 | 预期 | 实际 | 结论 |
|---|---|---|---|---|
| 1 | `cat /proc/zx-qosdump` | 与 §18 相符 | | |
| 2 | `read 0 0` | 稳定四字 | | |
| 2 | `write 31` + `read 31` | 读回一致 | | |
| 3 | `write 519` | 无 lockup、无误命中 | | |

任何一步与预期不符，就把该项标成“静态结论待修正”，不要继续往下走。
