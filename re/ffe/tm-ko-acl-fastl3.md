# tm.ko 的 ACL fast-L3 session（静态还原，未上机）

> 状态：**仅静态分析**。没有任何真机验证，不要据此直接打开硬件转发。
> 基线：原厂固件解压内核（Linux 4.1.25，8B8 构建）用 `vmlinux-to-elf` 重建
> kallsyms；`tm.ko` / `switch.ko` 用 llvm-objdump + capstone 交叉核对。

## 1. 这条路径是什么

`re/ffe/NOTES.md` 记录的 IPv6 卸载是 FFE 学习 → `npu_cap_nat6` 插件 → PPE
分类器。厂商还有第二条独立路径，在 `tm.ko` 里：**ACL fast-L3 session**。
它不经过 PPE，而是把一条流的匹配信息压成 60 字节表项，直接写进 TM 块的
ACL 哈希表（520 项 × 60 B），硬件按 CRC 桶命中后直接转发。

v4 和 v6 走同一套代码，差别只在 key 长度和「IPv6 next header +40」的偏移。

## 2. 调用链（符号来自该构建的 kallsyms）

```
（vmlinux 侧，PPE/NPU 路径，NOTES.md 已述）
ipv6_tcp_insert_flow -> ipv6_tcp_create_npu_flow -> __ffe_npu_create_flow
                     -> npu_cap_nat6_front_create

（tm.ko 侧，本文记录的路径）
zte_api_fast_l3_session_add          tm.ko+0x5ce74
  cla_list_hash_addr_gen             tm.ko+0x71a0   key(40B) -> CRC32
  tm_findFastIdxByTuple                             bucket + key -> 逻辑索引
  tm_acl_setMtchInfo.constprop.52    tm.ko+0x5781c  填 192B rule 的匹配段
  tm_acl_get_fastHashRule            tm.ko+0x48ec8  rule -> 60B 表项
  cla_set_hash_table                 tm.ko+0x5a24
    cla_set_indirect_rw_cmd          tm.ko+0x44c    -> 0x0E3005
    cla_set_indirect_rw_data         tm.ko+0x5b8    -> 0x0E3007
  tmOnuRegWrite                      tm.ko+0x3609c  28B 描述符表驱动
```

## 3. 哈希与桶

`crc32` 是非反射变体，多项式 `0x04C11DB7`，表在 `.data+0xa7c`，初值 0：

```c
crc = 0;
for (i = 0; i < 40; i++)
        crc = tab[(crc >> 24) ^ key[i]] ^ (crc << 8);
bucket = crc & 0x1ff;          /* 512 个桶 */
```

key 40 B = `rule+0x04` 起：源地址 16 + 目的地址 16 + 源端口 2 + 目的端口 2 +
协议/标志 4。

注意：`get_flowidx`（tm.ko+0x5cc84）是另一张 1024×48 B 的**软件**表
（`base+0xa68`，线性探测 `(idx+1)&0x3ff`），和这里的硬件表不是一回事。

## 4. 表几何与寄存器

| 逻辑索引 | bank | bank 内偏移 |
|---:|---:|---:|
| 0..255 | 2 | idx |
| 256..383 | 3 | idx-256 |
| 384..447 | 4 | idx-384 |
| 448..511 | 5 | idx-448 |
| 512..519 | 6 | idx-512 |

间接口（由 `tmOnuRegWrite` 的 28 B 描述符表驱动）：

| ID | 地址 | mask | 槽数 | 用途 |
|---:|---:|---:|---:|---|
| 0 | `0x0E3005` | `0x0FFFFFFF` | 1 | 命令字 |
| 1 | `0x0E3006` | `0x00000001` | 1 | 状态 bit0 |
| 2 | `0x0E3007` | `0xFFFFFFFF` | 17 | 数据口 |

写一条表项：

```c
/* 等状态位清零，最多轮询 19 次 */
while (readl(base + 0x0e3006) & 1)
        cpu_relax();
writel((0u << 27) | (bank << 22) | bank_off, base + 0x0e3005);  /* op=0：写 */
for (i = 14; i >= 0; i--)
        writel(((u32 *)entry)[i], base + 0x0e3007 + i);
```

另有 3 个直写寄存器（同一 TM 块）：

| 偏移 | 来源 | 位域 |
|---:|---|---|
| +0xaa0 | rule+0x70 | `[23:16]=L3[1]&0xf, [15:8]=L3[2], [7:0]=L3[3]` |
| +0xaa4 | rule+0x6c | `[7:4]=L3[0]&0xf, [3:0]=L3[1]>>4` |
| +0xaa8 | rule+0x74 | TTL / hop limit |

## 5. 60 B 表项

`+0x00..+0x12` 由 `tm_acl_get_fastHashRule` 里的 `strb`/`bfi` 序列逐条重放得到；
`+0x13` 起是 80 B `memcpy(rule+0x60)` 之后的分段重组（`sp+0x18 ↔ rule+0x60`）。

| 偏移 | 宽度 | 内容 |
|---:|---:|---|
| +0x00 | 1 | `[7]=rule[0xb0]&1, [6]=1, [5:3]=(rule[0xb1]&7)<<3, [2]=1, [1:0]=rule[0x18]&3` |
| +0x01 | 1 | `[7:4]=rule[0xb2]&0xf, [3:0]=(rule[0xb0]>>1)&0xf` |
| +0x02 | 1 | `(u16@rule[0xb2] >> 4) & 0xff` |
| +0x03 | 1 | `((third_arg & 0x7f) << 1) | 1` |
| +0x04 | 1 | `(third_arg >> 7) & 0xff` |
| +0x05 | 1 | 位域，语义未定（见 §6） |
| +0x06 | 1 | `((old&0x1f) | (r11<<5) | 0x10)`，再 `bfi rule[0xb1] bit1..3`，`|1` |
| +0x07 | 1 | `((u16@rule[2] ± 40) >> 3) & 0xff`（IPv6 +40，其它 -40） |
| +0x08 | 1 | `((r1&0xf)<<4) | 8 | (ubfx(r12,11,3))` |
| +0x09 | 1 | `((old&~3) | (r1>>4) | 4) & 7` |
| +0x0a | 1 | 0 |
| +0x0b | 1 | `((rule[0]&1)<<7) | ((rule[0xb8]&0x1f)<<2)` |
| +0x0c | 1 | `(rule[0]>>1) & 0x1f` |
| +0x0d | 1 | 0 |
| +0x0e | 1 | `(rule[0x1c]&4) ? ((rule[1]&7)<<6) : 0` |
| +0x0f | 1 | `(rule[0x1c]&4) ? ((rule[1]&7)>>2)&1 : 0` |
| +0x10 | 1 | `0x40 | ((rule[0x10]&1)<<5)` |
| +0x11 | 1 | 0 |
| +0x12 | 1 | `0x10 | ((rule[0x10]==0)<<2)`，bit3 清 0 |
| +0x13 | 2 | `rule[0x7b] << 8`（大端半字） |
| +0x15 | 16 | 值/掩码块，来自 `rule+0x68..0x77`（**不是** 16 B 全地址） |
| +0x25 | 16 | 值/掩码块，来自 `rule+0x88..0x97`（当前路径全 0） |
| +0x35 | 2 | 源端口，来自 `rule+0xa8` |
| +0x37 | 2 | 目的端口，来自 `rule+0xaa` |
| +0x39.. +0x3b | 3 | 0 |

其中 `r1 = ((rule[5]<<5)&0x20) | (rule[4]&0x1f)`，
`r12 = (u16@rule[2] ± 40) & 0xffff`，`r11 = r12 & 7`。

## 6. 未决（上机前必须闭环）

1. `0x0E3005` 的 `op=1` 是读还是写（`op=0` 已确认为写）。**没有可靠读回就没有自检**。
2. `tm_findFastIdxByTuple` 的冲突探测/淘汰纪律（线性探测？LRU？满表行为？）。
3. 表项 `+0x05`/`+0x06` 的位语义；`+0x03/+0x04` 里 15 bit 的 `third_arg`
   在硬件侧指向什么（疑为会话/间接索引）。
4. `rule+0x80`/`rule+0xa0`（16 B 全地址）在整个 `.text` 里**没有写入方**；
   结合 `tm_acl_setMtchInfo` 显式写 `0xff` 的行为，判断完整五元组只参与 CRC
   选桶，硬件表项只存「部分键 + `0xff` 通配 + 端口」。此判断未经真机确认。

## 7. 为什么不直接写成驱动

和 `NOTES.md` 里 IPv6 的结论一致：字段填错不会报错，只会静默丢包或错转发；
而 `0x0E3006` 只有 1 bit 状态，没有可靠的读回路径。没有读回校验就上硬件，
故障表现和「IPv6 本身不通」无法区分。所以这里只记录已确证的结构，
不提供可编译驱动。

## 8. 附：`npu_cap_nat6` 其实是分类器，没有寄存器序列

`NOTES.md` 把 `npu cap 各 front/backend 的寄存器序列` 列为未还原。实际拆下来，
`npu_cap_nat6` 这一支**没有寄存器可写**，它只做键匹配：

- 能力表 `npu_cap_filter_array`（`0xc06622d8`，4 项，步长 `0x28`）第 4 项：
  `+0x00` 名字 `"flow_ipv6_nat_filter"`，`+0x0c` = `npu_cap_nat6_front_create`
  （`0xc041e62c`），`+0x1c` = 2，`+0x20` = 400；**`+0x10/+0x14`（backend）为 0**。
- `npu_cap_nat6_front_create` 全长 `0x37c`，只调用 `__memzero` / `memcmp`，
  **没有一次 MMIO，也没有调用任何驱动 ops**。
- 它做的是：把「NAT 前」和「NAT 后」两套键各拼成 16 B，比较地址是否变了。

```c
struct nat6_cap_key {      /* 16 B，pre / post 各一份，放在栈上 */
        u8 *src;           /* L3 + 8  （IPv6 源地址） */
        u8 *dst;           /* L3 + 24 （IPv6 目的地址） */
        u16 sport;         /* TCP/UDP 头 +0 */
        u16 dport;         /* TCP/UDP 头 +2 */
        u8  proto;         /* L3 + 6（next header） */
        u8  tc;            /* IPv6 traffic class，见下 */
        u16 pad;
};
/* tc = ((L3[0] & 0xf) << 4) | (L3[1] >> 4)；非 TCP/UDP 时端口置 0 */
```

判定（返回 1 = 这条流需要 NAT6 能力）：

```c
if (!(flow->0x28 & 0x700))            return 0;
if (memcmp(pre->dst, post->dst, 16))  goto differ;
if (memcmp(pre->src, post->src, 16))  goto differ;
return 0;
differ:
flow->0x7c &= ~1;
return 1;
```

所以真正的写表在 NPU 驱动侧（`switch.ko`），链路是：

```
npu_hff_register            switch.ko+0x11e94
  <- l3_hardfastReg          switch.ko+0x27ec   注册 4 个回调 + 4 个 0x14 常量
       hf_set_l3_entry       switch.ko+0x2f64
         sw_acl_l3_hardfast_session_add  switch.ko+0x28e0   构造 168 B 表项
           hf_del_l3_entry / hf_query_l3_status / hf_entry_police2
```

也就是说 v6 的硬件写表用的是**同一套 168 B ACL session 表项**（`sw_acl_l3_hardfast_session_add`
开头就是 `memzero(entry, 168)`），vmlinux 侧并不存在第二套寄存器序列。
`npu_cap_*` 层的作用只是决定「这条流该不该交给驱动」，不碰硬件。

## 9. 168 B 表项：v6 地址落在 +0x04 / +0x14

`switch.ko` 的 `sw_acl_setMtchInfo`（`0x1e24`）填的就是这份 168 B 表项
（`sw_acl_l3_hardfast_session_add` 里的 `sp+0x30`，随后把它的指针整个传给
`tm.ko` 的 `zte_api_fast_l3_session_add`，见 `0x2aec`）。

| 表项偏移 | 宽度 | 内容 | 写入处 |
|---:|---:|---|---|
| +0x04 | 16 | 源 IPv6 地址（4×u32，原样拷贝，不做字节序转换） | `0x1eb4`..`0x1edc` |
| +0x14 | 16 | 目的 IPv6 地址（同上） | `0x1ee0`..`0x1f00` |
| +0x24 | 2 | 源端口 = `rev16(match+0x08)` | `0x1e6c` |
| +0x26 | 2 | 目的端口 = `rev16(match+0x0a)` | `0x1e58` |
| +0x28 | 1 | 协议号 = `match+0x10` | `0x1e7c` |

v4/v6 只有一个分支，靠 `match+0x0c` 的布尔标志判断（**不是** AF 常量）：

```c
/* 0x1e84: ldr r3,[match+0xc]; bics r3,r3,#2; bne v6 */
if ((match->is_v6 & ~2) == 0) {              /* 0 = IPv4 */
        *(u32 *)(e + 0x04) = match->src4;
        *(u32 *)(e + 0x14) = match->dst4;    /* 其余 12 B 保持 0 */
} else {                                      /* 1 = IPv6 */
        memcpy(e + 0x04, &match->src6, 16);
        memcpy(e + 0x14, &match->dst6, 16);
}
```

编译器把 `memcpy` 展开成 4 组 `ldr`/`str`（`0x1eb4`–`0x1f00`）。
`match+0x0c` 在生产者侧被写成 `1`（v6，`switch.ko 0x13a38`）或 `0`（v4，
`0x13c44`），所以 `bics r3, r3, #2` 的实质是「非 0 即 v6」。

两个要点：

- 这 32 B 地址正是 `tm.ko` 里 CRC32 的 key 前段（key 40 B 从 `entry+0x04` 起），
  所以**完整 v6 地址参与选桶**，而 60 B 硬件表项只存部分键 + `0xff` 掩码（见 §6）。
- 端口在进表项前做过 `rev16`，即表项里是主机序 u16；地址则是网络字节序原样拷贝。
- 结论：v4 / v6 共用同一条 `sw_acl_l3_hardfast_session_add → tm.ko` 通路，
  唯一差别是地址拷贝宽度（4 B vs 16 B）。

## 10. 124 B `match_info` 从哪来

`sw_acl_l3_hardfast_session_add` 的 arg0（也就是 `sw_acl_setMtchInfo` 的
匹配信息）不是 tm.ko 侧的东西，而是 `switch.ko` 的
`npu_drv_create_flow.part.3`（`0x138c4`）在栈上 `sp+0x4c` 现场拼出来的
124 B 描述符（`memzero(sp+0x4c, 124)`），再经 hff 回调表调用下去：

```
npu_drv_create_flow             switch.ko+0x14334   r4 = FFE 交下来的 npu flow
  -> npu_drv_create_flow.part.3  switch.ko+0x138c4   desc = sp+0x4c
       desc+0x00/04/08/0a/0c/10/18/1c/55  <- 由 r4 解包
       blx [hff_ops]             switch.ko+0x13fbc
         = hf_set_l3_entry       switch.ko+0x2f64
           = sw_acl_l3_hardfast_session_add   switch.ko+0x28e0   r0 = desc
             -> sw_acl_setMtchInfo(desc, entry168)
             -> zte_api_fast_l3_session_add(entry168, params)     tm.ko
```

字段来源（`0x139e8` 起）：

| desc 偏移 | 值 | 来源 |
|---:|---|---|
| +0x00 | 源地址 | `flow+0x10` 解析上下文 `+[+7]` 得 L3 头，取 L3+8 |
| +0x04 | 目的地址 | 同上，取 L3+24 |
| +0x08 / +0x0a | 源/目的端口（网络序） | L4 头，偏移取 `ctx+9`（TCP）或 `ctx+0xa`（UDP） |
| +0x0c | 1 = IPv6，0 = IPv4 | `flow+0x28` 的 `tst #0x700`：非零走 v6 分支 `0x13a34`，否则 v4 `0x13c40` |
| +0x10 | 协议号 | L3+6（IPv6 next header） |
| +0x18 / +0x1c | 设备名字符串 | `flow+0x14` 的字符串表，供 `get_sw_port_from_devname` |
| +0x55 | 队列号 | skb 选队结果（`0x13fb8`） |

两点值得记：

- 这里的 `flow+0x10` 就是 `npu_cap_nat6_front_create` 用的**同一个解析上下文**
  （`+7` = L3 偏移，`+9`/`+0xa` = L4 偏移），所以 vmlinux 侧的 cap 分类和
  switch.ko 侧的建表用的是同一套键，不存在两份解析。
- `desc+0x0c` 是 0/1 布尔而非 `AF_*` 常量，见 §9。

## 11. npu flow 对象的分配与填充

`__ffe_npu_create_flow(drv, flow)`（`0xc041d424`）里的 `flow` 不是 128 B 学习槽，
而是 `ffe_general_alloc_flow`（`0xc0413670`）单独分配的对象。初始化就发生在这个函数里：

| flow 偏移 | 初值 | 说明 |
|---:|---|---|
| +0x10 | key 缓冲 A | `ffe_init_flow_key(key, -1)` 填层标签；有源键时再 `ffe_copy_flow_key` |
| +0x14 | key 缓冲 B | 同上；`ffe_learn_pkt` 的复制目标 |
| +0x18 | `*(0xc061e0a0)` | 全局时间/上下文值 |
| +0x24 | 48 B shared 块 | `sharedata_alloc` + memzero |
| +0x28 | `0x01000000` | 能力/方向位（bit24）；之后由 cap 逻辑置 `0x700`（IPv6）等 |
| +0x34 | 分配入参 | 128 B 协议槽指针，`ffe_learn_pkt` 用它做身份比较 |
| +0x38/+0x3c | `&flow->0x38` | list_head 自环 |
| +0x68 | 92 B proto_state | `sharedata_alloc` + memzero，`state+0x42 = 16` |
| +0xa4/+0xa6 | 0 / `*(u16*)(全局+340)` | |

学习侧的填充在 `ffe_learn_pkt`（`0xc04130f8`）：

1. 取 per-CPU 签名区（`[全局]+0x9c`），用 `0x01010101` 掩码初始化 16 B 签名；
2. 遍历协议层（id ≤ 15，描述符 `+ id*0x40`），调用 parse 回调 `[desc+8]`；
3. 与学习槽表（`[全局]+4 + id*0x80`，128 B 步长）比较身份（`flow+0x34`）；
4. 命中后 `ffe_copy_flow_key(flow->[0x14], sig)`，再尾调用槽的 learn 回调
   `(*[flow+0x34 + 0x40])`。

创建侧（`__ffe_npu_create_flow`）：

```
npu_filter_frontend_hook(flow, 0, 2)
drv->[0x10](drv, flow)          -> switch.ko npu_drv_create_flow
drv->[0x40]++                   成功计数
npu_filter_backend_hook(flow, 0, 2)
if (!(flow->0x7c & 1) && drv->[0x24]) drv->[0x24](drv, flow)
```

顺带修正 `ffe-reconstructed.h` 里的 `struct ffe_flow_slot`：`+0x10/+0x14` 是
**key 缓冲指针**（不是 `sig[4]` 的延续，`sig` 在 key 缓冲里），`+0x24` 是 48 B
shared 块，`+0x34` 是 128 B 协议槽指针（不是 u64 id），`+0x68` 是 92 B
proto_state 指针。

**key 缓冲的字节语义已在 §12 闭合**：它们不是层标签，而是快照内的偏移。

## 12. key 缓冲的字节语义

`ffe_init_flow_key(key, mask)`（`0xc041321c`）逐字节写：

```
key[i] = (0x10 + Σ_{j<i} desc[j]->len) | 1     i = 0..15，len 取描述符 +0x28
```

低 bit0 = 1 表示「该层未解析/无效」；某层解析成功后，由协议回调把它改写成
**偶数的真实偏移**。偏移基址是 16，也就是包头部快照从 `key+0x10` 开始。

`ffe_copy_flow_key(dst, src)`（`0xc041306c`）印证了这个编码：

```c
for (i = 0; i < 16; i++) {
        if (src[i] & 1) continue;                      /* 该层缺失 */
        if (!(dst[i] & ~1)) continue;                  /* 目标没给偏移 */
        dst[i] &= ~1;                                   /* 清标记 */
        memcpy(dst + dst[i], src + i, desc[i]->len);    /* len = desc[i]+0x28 */
}
```

消费侧看 `ipv6_tcp_insert_flow`（`0xc041b748`）：

```
k  = flow->[0x10];      /* key 缓冲 */
L3 = k + k[7];          /* 0x10 + 前 7 层的累计长度；正常包就是 16 */
L4 = k + k[9];          /* TCP；UDP 走 k[0xa]，两者注册在不同的层槽位 */
```

随后它从 `L3+8 / L3+0x18` 取出 IPv6 源/目的地址、从 L4 取端口，喂进 hash 混合。
因为基址是 16，`L3+8` / `L3+24` 正好落在 IPv6 的 src/dst 上；`k[9]` 在
IPv6（40 B）之后，正好是 TCP 头位置。

所以 `switch.ko` 里那几行 `ldrb key[7]` / `key[9]` / `key[0xa]` 不是「层标签」，
而是**头部快照内的偏移**；bit0 是「本层无效」标记，真正使用时应为偶数。

## 13. IPv6 分类器盘点

`switch.ko` 里有 8 张静态 cap 表（`nm` 标成 `D`，每条 44 B），安装到
`g_sw_cap` 的固定槽位：

| 符号 | `.data` 偏移 | 用途 |
|---|---:|---|
| `npu_ipv6_l3tcpup_cap` | 0xa14 | v6 TCP 上行单播 |
| `npu_ipv6_l3udpup_cap` | 0xa40 | v6 UDP 上行 |
| `npu_ipv6_l3tcpdown_cap` | 0xa6c | v6 TCP 下行 |
| `npu_ipv6_l3udpdown_cap` | 0xa98 | v6 UDP 下行 |
| `npu_ipv4_l3tcpup/down_cap` | 0xac4 / 0xb1c | v4 对照 |
| `npu_ipv6_l2up/down_cap` | 0xb74 / 0xba0 | v6 二层桥接 |
| `npu_ipv6_mc_down_cap` | 0x964 | v6 组播 |

三条结论：

1. **v6 单播没有独立硬件引擎。** `npu_drv_create_flow` 的 v6 分支
   （`tst flow+0x28, #0x700`）只做一件事：把 124 B 描述符的 `+0x0c` 置 1
   （v4 置 0），随后走**同一张 ACL fast-L3 表**——`hf_set_l3_entry` →
   `sw_acl_l3_hardfast_session_add` → 168 B 表项 → tm.ko 60 B 表项。
   也就是说「IPv6 分类器」= §9–§12 已经还原完的那条链 + v6 地址字段，
   不存在第二套寄存器序列。
2. **v6 组播走另一张表。** `tm_ipv6table_add_set / delete_set / lookup_get`
   （tm.ko 导出），调用点是 `drv_add_mld_addr_gpon_sfu`（0xf65c）和
   `drv_del_igmp_addr_gpon_sfu`（0xeac0）——这是 MLD/IGMP 的组播地址表，
   与单播分类器无关。
3. **8 张 cap 本身是字段描述表，不是函数指针**：内容是一组小整数
   （`0x14/0x18/0x1c/0x1d/0x1e/0x1f`），up 与 down 只差一个字节
   （`0x1d` vs `0x1e`），说明它们是同一套 ACL 字段提取器的方向变体。

**未解**：cap 表的消费函数（谁按这些偏移去填 168 B 表项）还没定位到，
因此这几个字节的语义仍属推断；但结论 1 已经把 v6 单播的硬件路径钉死，
实现时不需要依赖 cap 表。

## 14. 参考实现：zx279128s-aclfast（默认关闭）

仓库里带了一份最小实现，只做“把表项写进去 / 看状态”，不接 flowtable：

- `files/.../zte/zx-aclfast.h` —— 纯逻辑：非反射 CRC-32（poly `0x04C11DB7`）、
  512 桶、520 槽的 bank 映射、命令字拼装、hex 解析。无内核依赖，
  因此可以在主机上编译测试。
- `files/.../zte/zx279128s-aclfast.c` —— `CONFIG_ZX_ACLFAST` 模块，默认
  `enable=0`；映射 tm 块后提供 `/proc/zx-aclfast`：`status`、`bank`、`crc`、
  `cmd`、`write`、`hdr`。未显式 `enable=1` 时所有写操作返回 `-EPERM`。
- `patches-6.18/036-...patch` —— 只加 Kconfig（默认 n）和 Makefile 一行。
- `tests/test-aclfast.c` —— 主机单测，已接进 `scripts/check.sh`
  （`ACL fast-L3 logic (crc/bank/cmd, -Werror)`）；其中 CRC 表头
  用厂商 `.data+0xa7c` 的前三项（`0`、`0x04c11db7`、`0x09823b6e`）做锚点。

之所以不自动建流：`0x0E3006` 只有 1 bit 状态，没有读回；在拿到真机读回证据
之前，任何自动下的表项都可能变成静默丢包。这个模块的用途就是让那次
真机校验有东西可跑。

## 15. IPv6 组播（MLD）硬件表

组播走的不是上面的 ACL 表，而是 tm.ko 里一张独立的 **49 槽表**。
入口是 `tm_ipv6table_add_set`（0x3bfcc）→ `sbrg_add_ipv6table`（0xf004），
后者用 `tmOnuGlbRegValidation` 的全局描述符表（`.data+0x1aec`）访问寄存器：

| 描述符 id | 寄存器 | mask | 槽数/步长 | 用途 |
|---:|---:|---:|---|---|
| 72 | `0x0E219C` | `0xFFFFFFFF` | 49 × 1 | 第一字数组 |
| 73 | `0x0E21CC` | `0xFFFFFFFF` | 49 × 1 | 第二字数组 |
| 74 | `0x0E2200` | `0xFF` | 49 × 1 | 每槽一字节（VLAN？） |
| 75 | `0x0E2230` | `0xFF` | 49 × 1 | 每槽一字节（标志？） |
| 76/77/78 | `0x0E2007/8/9` | `0xFFFFFFFF` | 1 | 三字数据口 |
| 79 | `0x0E2360` | `0xFFFF` | 1 | 控制 |
| 80..87 | `0x0E2361..68` | `0xFFFFFF` | 9 × 1 | 每槽扩展 |

写一条组播表项的序列（`sbrg_add_ipv6table` 0xf3e4–0xf44c）：

```
sbrg_set_indreg_wr_cfg(sel, data, ...)     /* 选目标槽 */
tmOnuRegWrite(78, word0, idx, ...)         /* 0x0E2007 */
tmOnuRegWrite(77, word1, idx, ...)         /* 0x0E2008 */
tmOnuRegWrite(76, word2, idx, ...)         /* 0x0E2009 */
```

索引由 `sbrg_hash`（0xc4b8）算：输入按类型取 76/268/60 字节，用一张
16 位查表（`LANCHOR1+24`）做逐字节混合，结果取低 **10 bit**；
随后 `sbrg_add_ipv6table`（0xf184）再把它换算成表内索引：

```
mode == 1 ? (hash & 0x7f) << 2 | 512      /* 128 槽 bank */
          : (hash << 2) & 0xff | 768      /* 256 槽 bank */
```

**注意这里出现了一处矛盾**：换算结果是字对齐的（`hash << 2`），
说明数组按 4 B 步长访问；但描述符表里 id 72–75 写的是 `stride=1`（字节）。
两种解释下 49 槽的落点不同，而且按 4 B 展开会越过相邻寄存器窗口
（`0x0E219C + 48*4 = 0x0E225C`，已经压到 `0x0E2200/0x0E2230` 上）。
所以目前的结论是：**表内索引按字对齐，描述符表的 stride 只对单寄存器有意义**；
逐槽解码要等真机数据。导出工具因此只 dump 原始窗口，不声称布局。

### 15.1 再看 lookup：入口在数据口，不在数组

`sbrg_lookup_ipv6table`（0xeb50）走的是同一条换算，随后是：

```
hash -> r6 = (mode == 1 ? (hash & 0x7f) << 2 | 512
                        : (hash << 2) & 0xff | 768)
sbrg_get_indreg_wr_cfg(sel, r6)
tmOnuRegRead(76) / tmOnuRegRead(77) / tmOnuRegRead(78)   /* 0x0E2007..9 */
```

也就是说**表项本身是那三个数据字**，由 `r6` 选槽；`0x0E219C`/`0x0E21CC`
那两组 49 槽数组不是表项存储，而是别的元数据（VLAN/标志之类），
它们的 `stride=1` 只是单寄存器语义。

按换算结果看间接地址空间：`512..1020`、步长 4 一档，对应 **128 个槽**
（mode=0 时 `768..1020` 是 64 个）。这和“49 槽”并不矛盾——49 是对外
可见的组播组数量，硬件槽位比它多。

这也解释了为什么删除路径（`sbrg_delete_ipv6table` 0xf8d0）用同一套
`hash << 2` 定位：三个字一起清，不需要逐数组扫。



要点：

- 组播是**独立硬件表**（49 槽、三字表项），与 §9–§13 的 ACL 单播表无关；
- 上游方向由 `drv_add_mld_addr_gpon_sfu`（0xf65c）/ `drv_del_igmp_addr_gpon_sfu`
  （0xeac0）驱动，属 MLD/IGMP snooping 的硬件落点；
- 这就是「L2/组播 flush 联动」缺口的实体：软件侧改了 MDB 之后，
  这里没有对应的 add/del，硬件表就会和软件表脱节。

## 16. QoS / ADM 的四块硬件

tm.ko 里 QoS 不是一块，而是四张寄存器表 + 一套分类入口：

| 表符号 | `.data` | 基址 | 作用 |
|---|---:|---:|---|
| `AdmRegTable` | 0x3c90 | `0x0E5000` | 令牌桶（policer） |
| `SchRegTable` | 0x6b48 | `0x0D5000` | 调度器（SP/WRR） |
| `QmgRegTable` | 0x6dbc | `0x0D3000` | 队列管理 |
| `RedRegTable` | 0x70d4 | `0x0D1000` | RED / WRED |

### 16.1 ADM（准入/限速）

- 间接窗口：`0x0E5005` 命令、`0x0E5006` 状态 bit0、`0x0E5007..0x0E500A`
  数据口（**4 个字**，比 ACL 的 15 字短）。
- 桶索引 0..31（`adm_set_bucket_c` 里 `cmp idx,#31`），值是 28 bit
  （`0x0FFFFFFF`），每次写前 `adm_get_ind_acc_done` 轮询 19 次。
- 每桶分散在数据口 word 0/1/2 上（`adm_set_ind_acc_data(0/1/2, ...)`），
  对应 C 桶 / E 桶 / 填充时间三组参数。
- 控制位（各自独立寄存器）：
  `adm_set_policing_enable`、`adm_set_color_enable`、`adm_set_credit_cmp_mode`、
  `adm_set_flow_stc_mode`、`adm_set_turnon_enable`、`adm_set_spend_byte_cfg`、
  `adm_set_protocol_pkt_map`、`adm_set_one_second`。
- 统计：`adm_get_pkt_stastc`、`adm_get_*_drop_protocal_packtcnt` 等。

这是标准的双桶三色标记：C（承诺）+ E（超额）+ 填充时间 + 色彩模式。

### 16.2 SCH / QMG / RED

- SCH：`0x0D5000` bit0..9 是 10 个队列的优先级/SP 使能，`0x0D5001`
  是 32 位调度掩码，`0x0D5002[7:0]` 是权重/门限。
- QMG：`0x0D3000[12:0]`/`[25:13]` 是两组 13 位队列门限，`0x0D3001/2/3`
  是开关与门限，`0x0D3011..0x0D3018` 是队列统计计数器。
- RED：`0x0D1001` 的 bit0..4 是 RED 开关组合，`0x0D1005` 高低两半是
  上/下门限，`0x0D1007` 是 5 槽参数表，`0x0D1010[12:0]` 是丢弃概率。

### 16.3 控制面

- 内核侧：`CSPKernel_QoS_QueueRun`（0xc040f578）、
  `CSPKernel_skb_SelectQueue`（0xc040f4b8）、`CSPKernelQoSRateLimitIoctl`、
  `QoSMACRateLimit{Add,Del}`。
- FFE 侧：`ffe_qos_ioctl_event`、`ffe_qos_notify_handler`（注册到 FFE 的
  事件链，流表变化时联动）。
- 配置面：`zte_api_sw_qos_{set,get}_port_schedule`、
  `zte_api_sw_qos_{add,del}_port_streamselect`、`zte_api_sw_qos_get_availbktid`。

### 16.4 现状

四块硬件目前**一块都没有实现**：仓库没有 SCH/QMG/RED/ADM 的任何寄存器写入，
也没有 SQM/qdisc 对接。要做的最小闭环是：先只做 ADM 的 32 个桶
（端口限速），因为它的窗口和数据口语义与 ACL 表同构，反汇编已经给全；
SCH/QMG 属于队列调度，改错会直接影响所有流量，风险比 ADM 高得多。

## 17. SCH / QMG 的寄存器语义（只读梳理，不写）

### 17.1 SCH（调度器，`0x0D5000`）

| id | 地址 | 位域 | 槽数 | 语义 |
|---:|---:|---|---:|---|
| 0..9 | `0x0D5000` | bit0..9 | 1 | 10 个队列的严格优先级（SP）使能 |
| 10 | `0x0D5001` | 32 bit | 1 | 全局调度配置字 |
| 11 | `0x0D5002` | `[7:0]` | 1 | 次级调度参数 |
| 12 | `0x0D5002` | bit8 | 1 | DWRR 使能 |
| 13 | `0x0D5005` | `0x8FCFFFFF` | 1 | 间接窗口命令字 |
| 14 | `0x0D5006` | bit0 | 1 | 间接访问完成位 |
| 15 | `0x0D5007` | 32 bit | **3**（stride 1） | 数据口 |
| 16 | `0x0D5009` | `[5:0]` | 1 | 整形填充时间/精度 |
| 17 | `0x0D500A` | `[17:0]` | 1 | 整形全局参数 |
| 18 | `0x0D50D0` | 32 bit | **41**（stride 1） | 每队列寄存器 |

间接访问的索引是 **(queue 0..39, 字段 sub 0..7)**，一条表项 3 个字：
`sch_get_up_queue_wrr_weight` 校验 `queue ≤ 39`、`sub ≤ 7`，然后
`sch_get_ind_acc_done` 轮询、`op=1` 命令、读 3 字。

配套 API（成对 up/dn）：

- 权重与混合调度：`sch_{set,get}_{up,dn}_queue_wrr_weight`、
  `sch_{set,get}_{up,dn}_que_sp_dwrr_cfg`、`sch_{set,get}_dwrr_enable`、
  `sch_{set,get}_secsch_{dwrr,sp_dwrr}_*`（次级调度器）
- 整形（token bucket）：`*_que_sharp_{enable,bucket_cap,fill_rate}`、
  `*_tcont_sharp_*`、`*_pq_sharp_*`、`sch_{set,get}_shp_fill_time`
- 老化：`sch_{set,get}_hw_{up,dn}_age_{enable,mode,time}`、`sw_age_*`、
  `oam_age_enable`
- GPON 绑定：`sch_{set,get}_quesch_mount_tcont_que`

### 17.2 QMG（队列管理，`0x0D3000`）

| id | 地址 | 位域 | 语义 |
|---:|---:|---|---|
| 0 | `0x0D3000` | `[12:0]` | 上行 RAM 门限 |
| 1 | `0x0D3000` | `[25:13]` | 下行 RAM 门限 |
| 2/3 | `0x0D3001` | bit0/bit1 | RAM 深度 / 外部 DDR 使能 |
| 4 | `0x0D3002` | `[1:0]` | DDR cache 模式 |
| 5 | `0x0D3003` | `[10:0]` | trap 配置 |
| 6..11 | `0x0D3011..0x0D3018` | 32 bit | 6 个队列统计计数器 |

`qmg_get_up_ram_thd` 就是 `tmOnuRegRead(0)` 取 `0x0D3000[12:0]`，可直接对照。

### 17.3 结论

- SCH/QMG 的字段含义是清楚的（SP+DWRR 混合、每队列整形、GPON T-CONT 绑定、
  RAM 门限），但**参数之间存在耦合**：改 SP/权重会改变所有队列的相对时延，
  改 RAM 门限会改变突发容忍度。
- 没有任何真机基线（默认值、厂商配置）之前，不建议写。这一节只作为
  将来做 QoS 时的寄存器字典：先读后写，先把默认值 dump 出来再动。

## 18. 默认值基线（从 init 函数静态导出）

来源：`tm_pon_tm_sch_initial`（0x45d9c）、`tm_pon_tm_qmg_initial`（0x3cb1c）、
`tm_pon_pp_adm_initial`（0x3e434）、`tm_pon_tm_red_initial`（0x3deac）。

> **这是厂商 init 写进寄存器的值，不是真机读回。**
> 用作「应该是什么」的参照；要当基线仍需上机 dump 一次做对照。

### SCH

| 项 | 默认值 |
|---|---|
| DWRR 使能 | 1 |
| 次级调度 DWRR 使能 | 1 |
| 队列整形使能 | 1 |
| T-CONT 整形使能 | 1 |
| 硬件老化 up / dn | 1 / 1 |
| 每 T-CONT（0..31）整形 | `0x186A00`（1,600,000） |
| 每队列（0..7）整形 | `0x186A00` |
| 老化时间 | `0x0D1CEF00` |
| 老化模式 | 1（up、dn 各写一次） |
| OAM 老化 | 1 |

### QMG

| 项 | 默认值 |
|---|---|
| `ext_ddr_only_enable` | 0 |
| `ddr_cache_enable` | 1 |
| `up_ram_thd` | 80（0x50） |
| `dn_ram_thd` | 8096（0x1FA0） |

后两项只在 `lan_up == 1` 时写；`lan_up == 0` 直接返回。

### ADM

| 项 | 默认值 |
|---|---|
| `turnon_enable` | 1 |
| `one_second` | 49664（0xC200） |
| 协议包限速 | proto 0/3/4/5/6 有设值 |
| 协议映射 | map 0/1/2 → 45 |

### RED

| 项 | 默认值 |
|---|---|
| `cfg_enable` | 0（RED 本身关） |
| `open_out_en` | 1 |
| `trap_color_en` | 1 |
| `share_mode` | 1 |
| `in_share_max` | 1023（0x3FF） |
| `up_out_share_max` | 16383（0x3FFF） |

### 18.1 单位与含义（已推导，不是猜测）

三条证据互相对上：

1. `sch_set_up_tcont_sharp_fill_rate` 校验 `rate < 0x200000`（21 bit），
   速率字段上限 2,097,151 —— 正好是 2.5G PON 上行（约 2 Gbps）的量级。
2. `tm_getFillcap` 的查表给出 `cap = rate × 125`（rate 128..20480 全对），
   即 **125 ms 的突发量**；rate 超过 20480 后回退成固定 `cap = 200000`，
   再大才用 `cap = rate >> 8`。
3. `tm_tcont_sharp_set` 在速率为 0 时回退 `2048000`，是 2 的整数幂附近
   （2,048,000），典型的「2 Gbps」写法。

结论：**`rate` 单位是 kbps**。于是厂商默认值：

- 每个 T-CONT / 队列统一整形 = `0x186A00` = **1,600,000 kbps = 1.6 Gbps**
- 速率传 0 时回退 = `2,048,000 kbps = 2 Gbps`
- 桶容量 = 125 ms 突发（小速率查表），大速率固定 200,000（≈200 Mbit）

所以 §17.3 里「统一整形是千兆硬上限」的担心**不成立**：1.6 Gbps 是 GPON
线路级默认，不是瓶颈；`fill_time = 0x1869 (6249)`、`spend_byte = 20` 是
令牌刷新粒度与最小消费单位，不影响速率上限。

真正要注意的只剩一点：这组值**对所有 T-CONT/队列一视同仁**，做端口限速前
必须先按目标重设，否则每个队列都被钉在同一个 1.6 Gbps 档位。










