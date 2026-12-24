# Known issues

The honest list, in two forms: a machine-readable block for tooling and grep, and one
short section per issue for the human who has to decide whether to care. "Verified" means
it was reproduced on this board with the evidence named; "unverified" means it is a
reasoned suspicion and must not be treated as a fact.

Schema: `id` is stable, `severity` is `blocker | major | minor`, `status` is
`open | mitigated | fixed | wontfix`, `surface` is what you are trying to do, `evidence`
points at something in the repository or at a measurement.

```yaml
- id: WIFI-ASSOC-HARD-HANG
  severity: major
  status: fixed
  surface: wi-fi
  symptom: a client associating stops the whole box - no console output, no ARP, no oops, no AER record
  verified: yes (docs/02 section P; board/ser-*.log)
  workaround: v1.3 auto-loads the radio after boot; if the box dies the pending marker retries the bring-up on the next boot (after 120 s, since 2026-10-25), so one power cycle recovers the router with Wi-Fi
  next: staged experiment plan in task list - one variable per flash cycle
  note: tigaotg (PR#1) verified dual-band APs, SSID/key change and reboot persistence on this hardware; repeated cold starts and association stress were NOT re-run. The PL310 io-read-lock flag is in the DTS since v1.3 (dmesg confirmed live on tigaotg's build)
- id: WIFI-COLD-BIND-HANG
  severity: major
  status: open
  surface: wi-fi
  symptom: the first firmware download after a power cycle succeeds on roughly one attempt in three
  verified: "yes (three cold boots on this exact image: hung, worked, hung)"
  workaround: since 2026-10-25 e2631-wifi-boot auto-heals - a boot that finds the pending marker clears it and retries the bring-up after 120 s instead of skipping the radio, and a bind that fails cleanly (box alive, radio never ready) gets the one documented rebind (e2631-wifi-on 0 again). A hang still costs one power cycle, but recovery no longer needs a manual reboot; deployed on the live unit as /etc/e2631-wifi-boot-hotfix until a flashed build ships the same logic in /sbin
  note: 2026-10-25 EP config-space comparison (live unit vs board/backup/vendor-ep0-config.txt) shows identical LnkCap/LnkCtl/LinkStatus - ASPM off, Gen1 x1, MPS128/MRRS512 on both - so the root cause is not EP configuration; it sits RC/PHY/driver-side, which means kernel work and a flash cycle. DevCtl differs only in the standard Linux error-reporting enable bits (ours 0x291f, vendor 0x2910)
- id: WIFI-OFF-BY-DEFAULT
  severity: minor
  status: fixed
  surface: wi-fi
  symptom: no radio until you run two commands
  verified: yes (v1.2); v1.3 replaces the two gates with START=95 deferred autoboot
  note: v1.3 default is AUTO-LOAD ON (tigaotg's verified sequencing); opt back out with /etc/e2631-wifi-noautoload. Current first-boot code provisions an OPEN setup AP and does not preset a root password; isolate the setup network and set both passwords immediately (older security-default notes did not match the implementation - wording from zwthys-cyber's fork). Since v1.4 the shipped /etc/config/wireless carries disabled radio sections so the LuCI Wireless page exists from the very first boot (dispatcher caches its menu verdict; zwzzrl's device finding)
- id: HB-CONSOLE-NOISE
  severity: minor
  status: fixed
  surface: console
  symptom: the liveness beacon printed a line to the serial console every 3 s, on every boot, forever
  verified: yes
  workaround: the diagnostic beacon is opt-in since v1.3 - "touch /etc/e2631-hb-enable" restores it
- id: FWSTATE-NEEDS-DEVMEM
  severity: minor
  status: open
  surface: debugging
  symptom: /sbin/e2631-fwstate cannot work in the shipped image ("no /dev/mem")
  verified: yes, on the box
  next: build/wsl/build-regprobe.sh produces the module that reads the same register
- id: DEVMEM-DROPPED
  severity: major
  status: fixed
  surface: kernel config
  symptom: CONFIG_DEVMEM=y is requested in both generic and the target fragment, and the built .config comes out "not set"
  verified: "yes - root cause identified 2026-10-28: include/kernel-defaults.mk:119 appends every CONFIG_KERNEL_* line of the TOP-LEVEL .config to the merged kernel config with the prefix stripped, and the kconfig.pl merge is last-wins. config/Config-kernel.in:1551 declares KERNEL_DEVMEM (default n), so the top-level .config carried '# CONFIG_KERNEL_DEVMEM is not set', which the passthrough turned into '# CONFIG_DEVMEM is not set' AFTER the merged =y lines (visible in build_dir as .config.target:1599 =y vs :8873 =n). Neither fragment was wrong and no kernel patch touched the Kconfig - the package-level option won. The passthrough is generic: ANY '# CONFIG_KERNEL_X is not set' in the top-level .config silently forces kernel symbol X to n; cross-checked against every =y request in generic+target, DEVMEM was the only victim"
  fix: ask for the symbol where it is actually decided - CONFIG_KERNEL_DEVMEM=y in seed/e2631.config (the upstream-sanctioned passthrough), not another fragment edit. After the v1.4 build the out config must read CONFIG_DEVMEM=y with STRICT_DEVMEM/IO_STRICT_DEVMEM explicitly not set and GENERIC_LIB_DEVMEM_IS_ALLOWED=y
  note: on-device acceptance (fwstate reading MT_TOP_MISC through /dev/mem) still needs a flash cycle and stays unchecked under the offline-only rule; FWSTATE-NEEDS-DEVMEM therefore remains open
- id: WIFI-2G4-UNVERIFIED
  severity: minor
  status: fixed
  surface: wi-fi
  symptom: the 5G AP is confirmed from a phone; the 2.4G radio had never been verified on air
  verified: "yes, by tigaotg (PR#1 handoff): phy0-ap0 2.4 GHz ch1 and phy1-ap0 5 GHz ch36 both reached AP-ENABLED and broadcast without logging in"
- id: ETH-THROUGHPUT-CEILING
  severity: major
  status: fixed
  surface: ethernet
  symptom: link trains at 1 Gbps; v1.2 plateaued at ~305/190 Mbit/s with no offload at all
  verified: yes - v1.3 measured 395 Mbps SUSTAINED via OPPO-mall CDN (32 browser threads), CPU 7%, WAN software counter flat (PPE forwards without touching the CPU stack); the earlier "200M ceiling" across three CDNs and 48 connections was Tencent-CDN per-IP rate limiting, not the router
  cause: v1.2 shipped no flow offload (missing kmod-nft-offload + the firewall flag) although the gmac driver has had the full PPE hardware path (zx279128s-ppe.c, TC_SETUP_FT) all along; WiFi-originated flows are architecturally rejected by the PPE (ingress must be a switch port) and stay on the CPU software path (~200M) - the vendor reaches gigabit over WiFi only via its private IDM/NPP engines on the 4.1 kernel
  workaround: none needed for wired; do NOT use /proc/net/dev WAN counters to measure PPE traffic (hardware-forwarded packets are invisible there) - read ppe_flows in /sys/kernel/debug/92000000.ethernet/dma_state instead
  next: find an unthrottled server to probe the true PPE ceiling (395M was still climbing when stopped); PPPoE uplinks may not take the hardware path (sibling ZX279133 hit exactly that)

- id: WIFI-FWD-THROUGHPUT
  severity: minor
  status: fixed
  surface: wi-fi
  symptom: routed WAN->Wi-Fi download on 5G HE80 was ~200 Mbit/s with both A9 cores saturated
  verified: yes on hardware (E2638 = E2631 board on v1.9.0, 2026-11-29, local routed testbed, AX211 5G HE80) - two layers measured in one image - the ACP coherent-DMA layer alone ~200 -> ~450 Mbit/s; adding the IDM direct path ~450 -> 848-867 Mbit/s 4-stream, 877 single-stream, both cores with idle headroom, 1 GiB sha256 identical to wired. IDM debugfs showed bridge=br-lan, flows offloaded, the upstream-ACK path active (up_diverted climbing), 4.8 M frames with zero rx_bad_len/nomem and no interrupt storm.
  cause: not the mt76/mac80211 stack but non-coherent DMA cache maintenance - every MT7916 TX map/unmap and every gmac RX memcpy out of the non-cacheable BMU pool goes through the global L2C lock this SoC needs (CONFIG_CACHE_L2X0_IO_LOCK, patch 005); and the PPE hardware flowtable only accepts switch-port ingress, so Wi-Fi station flows were rejected and stayed on the CPU. The vendor avoids both by running the radio DMA through the A9 ACP (coherent) and handing the station flows to the NPP IDM.
  workaround: none needed - on by default. Layer 1 (ACP coherent DMA: DT dma-coherent + acp node + mach window, mt76 skips cache maintenance and outer_sync, gmac RX copies through a cacheable alias, sta_poll rate-limited). Layer 2 (IDM: a flow whose egress is the LAN bridge - a Wi-Fi station - is NATed by the PPE and sent to bridge port 6 = IDM0, from where zx279128s-idm.c hands it straight to the bridge with no copy; the pure TCP ACKs of those flows are injected back through the IDM from an ingress hook on the Wi-Fi netdevs). Runtime A/B: zx279128s_eth params idm= and idm_up=; state in /sys/kernel/debug/92000000.ethernet/idm. See docs/wifi-accel.md.
  note: IPv6 and non-ACK upstream data stay on the (now coherent) CPU path; the PPE flow table holds 128 entries, overflow falls back to software.
- id: PPE-IPV6-TCP
  severity: major
  status: mitigated
  surface: ethernet + ipv6
  symptom: "with flow_offloading_hw=1, a LAN client -> router IPv6 TCP connection completes the handshake in ~1 ms and then no payload ever arrives (0 bytes, timeout); IPv4 over the same port and ICMPv6 are fine, so it reads as a random hang. Also stalls IPv6 TCP through the router."
  verified: "yes on hardware by the zwzzrl fork (2026-10-27, freshly flashed image with the v1.3 default 1/1): 1/1 -> connect ok, 0 bytes, 6 s timeout; 1/0 and 0/0 -> HTTP/1.0 200 OK in 1 ms. Reproduced on ports 80/22/53 with both ULA and fe80 destinations, flipped every time by fw4 stop/start. The mechanism is read off the driver source: zx_update_traps() cleared the IPv6 ethertype trap whenever sw_members != 0 (br-lan always has members) while zx_update_mac_tables() had moved our MACs from the trap-DMAC table into the ONU routed table, and the classifier holds IPv4 rules only (zx_ppe_v4_index/zx_ppe_v4_rule) - so an IPv6 frame addressed to the router had no path to the CPU left"
  workaround: "v1.4 fixes the driver instead of dropping the feature (owner decision: wired acceleration stays on by default): the overlay copy of zx279128s-ppe.c keeps the IPv6 ethertype trap on whenever the PPE is active, so IPv6 always reaches the CPU (the trap fires before the flow lookup) and rides the software path - correct, LAN-to-LAN included - while IPv4 keeps the PPE. [实测 for the bug + mechanism; 推断 for the fix: the change is source-verified against the fork's measurements but has NOT been device-verified on this build - if IPv6 TCP stalls again, switch off 硬件流量卸载 in LuCI (Network -> Firewall), which is the fork's measured-good state, and report it]"
  next: "device-verify the trap fix on an IPv6-capable uplink (the fork's exact repro: connect + fetch over ULA and fe80 with 1/1). The vendor's own answer is a full IPv6 classifier (per-class NPU caps npu_ipv6_l3tcp{up,down}_cap, IPv6 SNAT/DNAT RAM, NPTv6, local-IPv6 register files - stock vmlinux never uses nf_flow_table/TC_SETUP_FT at all); replicating it is the large-change option and stays out of scope. Cost of the current fix: IPv6 LAN-to-LAN bridges over the CPU while offload is on"
- id: PPE-PPPOE
  severity: major
  status: fixed
  surface: ethernet + pppoe
  symptom: "with flow_offloading_hw=1 and a PPPoE uplink, the session dials and connections open, then every downstream packet of an offloaded connection is lost (the first 40-byte ACK included) until the client resets: 'dials fine, TCP almost dead'. flow_offloading_hw=0 on the same link works."
  verified: "yes on hardware (E2638 = E2631 board on v1.9.0, 2026-11-28) with a loopback testbed: rp-pppoe server in kernel mode (pppoe-server -k) on a LAN host, the box dialing it over br-lan, another LAN host as client, so both directions cross the PPE on one port (a plain-IPv4 control over the same path reaches 881-920 Mbit/s with the CPU ~90 % idle). Before: a capture on the server shows the client retransmitting its request while none of the server's segments arrive, then RST. With this change (run on the v1.9.0 kernel by redirecting the built-in zx_ppe_flow_add to the same source): 256 MiB download 888-918 Mbit/s and upload 593-628 Mbit/s with matching sha256, four parallel downloads intact, CPU ~98 % idle, the subnet's session id visible in the driver state during the transfer; upstream frames on the wire carry ver/type 0x11, code 0, the session id, PPPoE length = IP length + 2 and PPP protocol 0x0021, TTL decremented and SNAT applied. 1472-byte UDP payloads (1500-byte IP) are lost when the upstream half is offloaded and arrive (fragmented by the CPU) when it is not. The in_vlan_ingress skip was added after the hardware run (compile-tested; it only matters for bridge VLAN filtering)."
  cause: "zx_ppe_flow_add() rejected the upstream half (FLOW_ACTION_PPPOE_PUSH) but accepted the downstream half: nf_flow_table records the ingress PPPoE encapsulation in the tuple, not in the match, and the classifier parses through the PPPoE header (the stock fast-path rules leave the pppoe flag out of the key), so the frame hit the plain-IPv4 entry and left with the header still on."
  workaround: "fixed in the overlay zx279128s-ppe.c with the stock firmware's packet-modifier programs (formats from tm.ko pp_pm_set_{flow,sub_ram,cmd_ram,pppoe_session_id_ram}_info and opcDbAddCmdInfoToList): the flow entry's sub_ram_index (bits 59-68) selects a SUB entry with pppoe_en and a CMD list - upstream SKIP 6, SKIP 0x8000, REP 0x8864, PPPOE, NO_MODIFY, the session id coming from the per-subnet session RAM (PM table 9); downstream SKIP 6, SKIP 0x8000, REP 0x0800, DEL 4, NO_MODIFY - and the hash entry records the length change (pkt_len_changed, +8 / -8). The ingress encapsulation is read from the nf_flow_table tuple (the cookie); other ingress encapsulations are refused like their egress counterparts already were."
  note: "the PPE does no MTU check after inserting the header, so the upstream half of UDP flows stays on the CPU (fragmentation works there) while their downstream half is offloaded; TCP relies on fw4 mtu_fix (MSS clamping, on for the wan zone by default). Writing 0x38c088 / 0x38c098 (the L3 MTU registers in zx_ppe_regs) did not change this; the vendor's own MTU settings go through tm.ko tmOnuRegWrite(6/7) and are not located yet. Not yet measured on a real ISP PPPoE line."
- id: USERDATA-EXTROOT
  severity: minor
  status: mitigated
  surface: storage
  symptom: the 47 MiB window behind both image slots (0x3f00000..0x6e00000) is unused while the internal jffs2 overlay holds only ~8 MiB
  verified: yes - the window is free in every vendor version checked (all four upgrade packages 4B4..8B8 declare identical slot tables ending at 0x3f00000; the stock kernel declares nothing beyond 0x2fc0000; the programmer dump shows 0x3cc0000..0x72c0000 erased); tigaotg ran a UBIFS extroot on it for weeks
  workaround: "v1.3 ships the partition plus a gated extroot: preinit attaches the UBI only, /etc/init.d/e2631-userdata enables the fstab mount only after reading a real UBIFS superblock (magic 0x06101831), and /sbin/e2631-userdata-init formats the volume only under an explicit E2631_CONFIRM"
  note: boot can never format the volume (a read-write mount of a blank volume would auto-format it; the gate keeps that out of the boot path). The JFFS2-to-UBIFS migration prototype from PR#1 is NOT shipped - whiteouts/xattrs/power-fail atomicity are unsolved there
- id: PACK-NEEDS-VENDOR-TEMPLATE
  severity: major
  status: fixed
  surface: packaging
  symptom: no flashable package without one official E2631 upgrade package as a version-header template
  verified: yes
  note: "fixed by commit 8dfcf4d (2026-10-15): seed/vendor-verhdr-8b8.bin (532 B) ships in-repo as the default; packing with it reproduced the published v1.2 byte for byte. A fully synthesized header remains untested against the vendor page - see the human-readable section below"
- id: ROOTFS-SLOT-ASSUMPTION
  severity: blocker
  status: mitigated
  surface: flashing
  symptom: "an image written to SLOT 0 panics at boot (\"VFS: Unable to mount root fs on /dev/mtdblock7\") and reboot-loops"
  verified: "yes (2026-10-24 serial log, v1.3 first flash: cspboot table showed our kernel@0x700000[0x3fffe0] fs@0xb00000 in slot 0 with serial 0x31 vs vendor@slot1 0x30; the kernel's rootfs partition was hard-wired to the slot-1 window 0x2700000, so mtd7 read encrypted vendor bytes from slot 1)"
  workaround: "v1.4 replaces the bootpara fixup with the zx279128s-slotpart MTD partition parser (compatible 'zte,zx279128s-slotpart'). The v1.3 fixup's premise did not hold on hardware: it read cspboot's bootpara block from RAM at 0x40007000, which the zImage decompressor uses as page tables (dumped on the serial console - it never once found its signature and always fell back to the built-in slot-1 layout). The parser instead re-derives cspboot's decision from the flash itself at partition-parse time - reads both slot headers through the normal mtd path, keeps the valid CRC1 with the higher serial, ties to slot 0 - and on a slot-0 boot moves exactly two partitions (rootfs, slot1-header) into slot 0, keeping the row count and every label so root=/dev/mtdblockN stays correct. Every failure (unreadable/invalid headers, missing DT data) keeps the built-in slot-1 layout, so there is no new failure mode. Decision logic passes 11/11 host unit tests on the exact code the kernel runs (tests/test-slotpart-decisions.c, g_slot_tool); on-device acceptance - actually booting from slot 0 - still needs a flash cycle and stays unchecked under the offline-only rule, hence mitigated, not fixed"
  note: the assumption was architectural since v1.0 (the DTS comment said "OpenWrt is installed into slot 1"); October's 16/16 flashes all wrote slot 1 because the vendor system was always the active one in slot 0 - the precondition broke for the first time on 2026-10-24 after serial churn. As of P0-0 the writers are content-guarded instead of slot-numbered (upgrade in place of the running slot, install requires --replace-other-system to touch another system), and the dts partitions node now carries compatible "zte,zx279128s-slotpart" with the slot geometry the parser reads
- id: ZTE-MESH-CONTROLLER
  severity: minor
  status: open
  surface: mesh
  symptom: "the ZTE mesh controller (vendored cnjn/zte-mesh: the factory multiapd in a private IPC/network/mount namespace) has never run on THIS board"
  verified: no - upstream verified it end to end on the SR1010/ZX279133 with real ZTE child routers (Z506); on E2631 only the packaging is verified
  workaround: "the service ships DISABLED; enabling it pushes the configured Wi-Fi profile to every ZTE child router on br-lan (LuCI: Network -> ZTE Mesh)"
  note: "adaptations from upstream: @TARGET_sanechips instead of @TARGET_zte, PKGARCH dropped (the ARM32 vendor binary is native on this Cortex-A9; on the ZX279133 it runs under AArch64 compat), config default enabled 0 and SSID E2631 instead of ImmortalWrt. Kernel prereqs already on: CONFIG_SYSVIPC, CONFIG_IPC_NS, NET_SCHED; kmod-veth/kmod-sched-core/ip-full come in as deps. The runtime tarball carries proprietary ZTE binaries (marked nonshared), same redistribution posture as the vendor-materials release"
- id: FACTORY-SSID-FROM-TAG
  severity: minor
  status: fixed
  surface: wi-fi
  symptom: the first-boot SSID was a hard-coded "E2631" instead of this unit's own factory name
  verified: "the tag pipeline was validated against the real dump (build/board/backup/mtd2-tag.bin: pair \"ChinaNet-ygckk9\"/\"ChinaNet-ygckk9-5G\", plus what looks like the factory key pair \"dthe3524\" twice); on-device run pending"
  workaround: none needed - e2631-wifi-boot scans the tag's first page for a printable run S whose S+"-5G" sibling also exists (self-validating, no byte offsets pinned), falling back to "E2631"
  note: the tag also carries SN, carrier code (1630@CTCC on this unit) and model "ZXHN E2631"; the factory-key pair was deliberately NOT auto-used - confirm it against the label sticker first
- id: LED-DAEMON-NOOP
  severity: major
  status: fixed
  surface: leds
  symptom: the LED daemon had never driven a single LED since day one
  verified: yes - find_led matched "*:<colour>" but the LED names are "<colour>:<function>" (red:status, green:wan-online), so $red/$green/$blue were always empty
  workaround: fixed in v1.3 - names matched on either side, /etc/diag.sh overlay replaces the stock boot-blink (600 ms slow) and stops the done state lighting green unconditionally
  note: "v1.3 semantics (user-specified): boot <45s red slow blink -> online green steady / offline red steady -> red-to-green on connect, 2 s default-route poll"
- id: NETUNE-RESET-ON-RELOAD
  severity: minor
  status: fixed
  surface: network
  symptom: rps_cpus flips back to 1 (CPU0) around link events despite the boot-time netune
  verified: "yes - watched live through a wan bounce: ifup sets 2, fw4's procd-triggered reload resets it to 1 one to three seconds later"
  workaround: v1.3 ships /sbin/e2631-netune-apply called from the iface hotplug (fast path) and every minute from cron (backstop - last writer wins)
- id: JSMIN-CHANGES-HTDOCS-MD5
  severity: minor
  status: fixed
  surface: build
  symptom: "the md5 of a JS view in the image never matches the source copy, and grep for source-formatted strings finds nothing - looks exactly like a stale build cache"
  verified: "yes - chased as a cache bug for four hours (apk purge + staging purge + full target clean + three rebuilds); the md5 difference was CONFIG_LUCI_JSMIN=y all along (feeds/luci/luci.mk compresses every htdocs JS during package install)"
  workaround: "compare by minification-safe substrings (expect:{ not expect: {), never by md5 against the source; the fixes WERE in the image every time"
- id: SPI-NAND-PART-COVERAGE
  severity: major
  status: open
  surface: flashing another board
  symptom: an unrecognized SPI-NAND ID prevents the Linux MTD device from appearing, so the kernel cannot mount rootfs
  verified: E2631 boot logs show both cd:71 and 01:15, see the chip table below
  note: validate detection, read/write behavior and extroot independently on each batch
- id: APPLY-COPIES-NOT-SYNC
  severity: minor
  status: mitigated
  surface: build
  symptom: a patch deleted from overlay/ stays in the tree and keeps being applied
  verified: yes (two abandoned Dosilicon SPI-NAND patches survived their own deletion)
  workaround: apply.sh now lists tree patches that are in neither the base commit nor overlay/
- id: GENERIC-FRAGMENT-WINS
  severity: minor
  status: fixed
  surface: kernel config
  symptom: asking for a symbol in target/linux/sanechips/config-6.18 changes nothing when generic names it as "is not set"
  verified: yes (softlockup / hung-task detectors)
  workaround: flip it where it is decided; the witness is the built kernel's own .config, never a fragment
- id: WINDOWS-CHECKOUT-TRAPS
  severity: minor
  status: mitigated
  surface: build
  symptom: a CRLF working copy breaks kconfig ("unknown statement \"If\""); a case-insensitive filesystem collapses path pairs that differ only in case
  verified: yes (13 pairs were silently merged once)
  workaround: .gitattributes forces LF; build from `git archive HEAD | tar -x`; compare trees by blob hash, not by name
- id: SUPGRADE-NEEDS-A-BROWSER
  severity: minor
  status: wontfix
  surface: flashing
  symptom: the vendor page's login is RSA + sha256(plaintext + salt) with a CSRF pre-authorisation, so route A cannot be scripted here
  verified: yes (docs/02 section E)
  workaround: log in once in a browser and pick the file; or use host/stage.mjs over the vendor telnet service
- id: DELIVERY-SOURCE-MUST-MATCH-THE-NIC
  severity: minor
  status: mitigated
  surface: flashing
  symptom: host/stage.mjs serves the file from the PC address it is told, and the box can only reach the interface actually wired to it
  verified: yes (the PC's LAN address moved 192.168.5.5 -> 192.168.5.17 when the adapter changed)
  workaround: pass --pc with the address of the interface that has the router on it
- id: NO-CI
  severity: minor
  status: fixed
  surface: contributing
  symptom: nothing runs on a push; the build happens on someone's machine
  verified: yes - .github/workflows/check.yml (make check on push/PR + the upgrade-check refusal assertion) and firmware.yml (on-demand build + prerelease with SHA256SUMS), adopted from the zwthys-cyber fork and adapted; note the workflows are local-only until the owner pushes
  note: the old 'deliberate' note protected a one-machine build; the gates were already CI-shaped (make check), the fork proved it
- id: SLOTPART-DROPS-OF-NODE
  severity: blocker
  status: fixed
  surface: ethernet
  symptom: "v1.6 shipped with NO wired netdevs at all (only br-lan/lo/wifi): dmesg showed 'platform 92000000.ethernet: deferred probe pending' and /sys/class/net had no lan1/lan2/lan3/wan, so there was no WAN uplink (WiFi worked, no internet)"
  verified: "yes, on the box (2026-10-28, v1.6 flashed): devices_deferred listed 92000000.ethernet with no driver bound; mdio bus and PHYs 10-13 were fine"
  cause: "the zx279128s-slotpart parser returned mtd_partition entries without of_node. The gmac driver gets its MAC addresses through of_get_mac_address() from the nvmem cell macaddr_tag_1e on the tag partition; with no of_node the nvmem-layout never registers and of_get_mac_address() returns -EPROBE_DEFER for ever -> probe deferred forever. The fixed-partitions parser it replaced had set of_node, so v1.5 was fine"
  workaround: fixed in v1.7 - the parser now carries the borrowed DT node (out[i].of_node = parts[i].np), guarded by an apply.sh assertion that would have caught it; a WARN from zx_ffe_init's proc_create (name contained a slash) was fixed in the same pass
  note: this is exactly the failure class a static gate cannot see - the image was BOOT-READY and every CRC passed; only the deferred-probe list on a live box showed it
- id: WAN-SSH-UNREACHABLE
  severity: major
  status: fixed
  surface: debugging
  symptom: with the router hung BELOW the main router (PC on the upstream LAN, this box's WAN port DHCP'd from it), SSH to the WAN address was refused by the wan-zone input rule - the box was undebuggable from exactly the direction it sits in
  verified: "yes (owner setup, 2026-10-28); dropbear already listens on every interface, only the firewall blocked it"
  workaround: the image ships firewall traffic rules accepting tcp/22 (and, since v1.8, tcp/80+443 for the LuCI page) on the wan zone from 192.168.0.0/16 and 10.0.0.0/8 (etc/uci-defaults/63_e2631_wan_access). Verified live on v1.7: ssh root@192.168.5.19 and http://192.168.5.19 both answer from the main-router LAN. Stated plainly: first boot has no root password and dropbear accepts empty passwords until one is set - with this rule anyone on the upstream LAN can root the box until you set a password. Set it first, or delete the rule in LuCI
  note: the vendor box exposes telnet on its LAN-facing side with a factory password - the equivalent posture, minus the WAN-zone scoping
- id: WIRELESS-PROFILE-VENDOR-FACTS
  severity: minor
  status: fixed
  surface: wi-fi alignment
  symptom: the vendor wireless profile was assumed to run 2.4G at 40 MHz; the pulled profiles say otherwise, and our defaults were set on that assumption
  verified: "yes [实测 2026-10-28, telnet read-only]: vendor DBDC profiles (board/backup/wireless-dat/) show 2.4G = WirelessMode 16 (11ax) with HT_BW=0 (20 MHz), channel 6 fixed, TxPower 100% ; 5G = WirelessMode 17, HT_BW=1, channel 36 (HE80 block), CN. FFE runtime (/proc/zte/sys/ffe/cmd, version 3.6.6) exposes per-protocol 0/1/2 switches (FFE software fast-path vs NPU hardware offload), acc_thresh, rps_cpu_map/rps_tx_queue_max (the FFE owns RPS - every vendor netdev shows rps_cpus=0), and the idm IRQ is pinned to CPU1 (4.1M hits) with pon_tm on CPU0; idm1 carried 2.6 GB of real WiFi traffic (idm0 zero) - the accel handoff channel confirmed live"
  workaround: our 2.4G stays HE40+noscan - it EXCEEDS the vendor's own 20 MHz and is the only way a 2.4G link can negotiate >=500M (2x2 HE40=574M PHY; the vendor's 20 MHz tops at 287M on both stacks). One-line revert to vendor parity: uci set wireless.radio0.htmode=HE20; uci delete wireless.radio0.noscan
  note: l1profile references single-SKU tables (mt7916-sku.dat / -bf.dat) that do NOT exist on this unit - per-rate TX power comes from the EEPROM, which we already pass through whole
- id: REGDB-NOT-SHIPPED
  severity: minor
  status: fixed
  surface: wi-fi regulatory
  symptom: "# CONFIG_PACKAGE_wireless-regdb=y was commented out in the seed, so the image leaned on the driver's built-in regdomain and `iw reg get` reported the default instead of a database-backed CN view"
  verified: yes (seed/e2631.config inspection)
  workaround: v1.4 selects CONFIG_PACKAGE_wireless-regdb=y; the shipped etc/config/wireless sets country CN on both radios
  note: on-air acceptance (per-channel power table, DFS CAC behaviour) needs a radio and stays unchecked under the offline-only rule
- id: USERDATA-OFFSET-CONSTANT
  severity: blocker
  status: fixed
  surface: storage
  symptom: "/sbin/e2631-userdata-init refused with 'mtd10 starts at 66060288, expected >= 0x3f00000' although the offset IS 0x3f00000 - the 47 MiB partition could never be initialised"
  verified: "yes on the box (2026-10-28, v1.7): plan refused; 0x3f00000 = 66060288, the code compared against a hand-converted 66384896"
  cause: "the hex-to-decimal conversion of the window start was wrong by 324608 bytes (66384896 vs 66060288) in e2631-userdata-init and lib/preinit/79_e2631_userdata"
  workaround: both places now use $((0x3f00000)) so the constant cannot drift from the comment; after the fix the init formats 376 erase blocks into a 42.6 MiB UBI volume (37.5 MiB usable), mounts rw and passes a 20 MiB write
  note: the volume is deliberately left DISABLED (fstab.e2631_extroot.enabled=0) - enabling it moves /overlay to the empty volume on the next boot, and nothing migrates the current config
- id: UBIFS-MAGIC-BYTE-ORDER
  severity: major
  status: fixed
  surface: storage
  symptom: "every 'is this volume UBIFS?' test said no even for a freshly formatted volume - extroot could never activate"
  verified: "yes on the box: the volume's first four bytes are 31 18 10 06 (0x06101831 little-endian) and mount -t ubifs succeeded, while the scripts compared the md5 of 06 10 18 31"
  cause: "the md5 constant used for the magic (2c877f78...) is the big-endian byte sequence; the on-disk order is little-endian (md5 570471ba...). e2631-preflight additionally read the raw mtd partition (the UBI erase-counter header 'UBI#') and compared sha256 output against a 32-char md5 string"
  workaround: "all five sites now use 570471baa3a367a44fa9baef107a7216 (preflight switched to the UBI volume and the sha256 of the little-endian magic); userdata-status reports READY:/dev/ubi0_0 (formatted UBIFS)"
- id: USE_PROCD-ZERO-IS-NOT-OFF
  severity: major
  status: fixed
  surface: boot services
  symptom: "the extroot activation gate never ran at boot (fstab stayed enabled=0 after a formatted volume appeared), and the boot-time netune tuning was a no-op"
  verified: "yes: /etc/init.d/e2631-userdata start returned 0 with no kmsg line and no fstab change; the script carries USE_PROCD=0"
  cause: "rc.common tests [ -n \"$USE_PROCD\" ]; the string 0 is non-empty, so the script is treated as procd-managed and its start() is replaced by a wrapper that does nothing (no procd instance is ever opened)"
  workaround: "the line is gone from e2631-userdata and e2631-netune (unset = the script's own start runs); after the fix the gate logs 'formatted volume found, extroot enabled' and sets enabled=1"
- id: VERSION-NUMBERING
  severity: minor
  status: fixed
  surface: release
  symptom: release/version strings were two-part (v1.3, v1.7), which made "is this newer" ambiguous and invites tag/version drift
  verified: yes (owner decision 2026-10-29)
  workaround: from v1.8.0 on, /etc/e2631-version and E2631_VERSION use three parts (vMAJOR.MINOR.PATCH); the updater's numeric compare already handles any component count (1.8.0 > 1.7, 1.10.0 > 1.9.9)
  note: keep release tags and /etc/e2631-version in the same three-part shape from now on
- id: UPGRADE-VERSION-COMPARE
  severity: major
  status: fixed
  surface: online update
  symptom: "e2631-upgrade check reported 'update available: v1.3' on a v1.7 build - the online updater offered a downgrade to the last GitHub release"
  verified: "yes on the box (2026-10-29, v1.7): running 'OpenWrt v1.7', newest release 'v1.3', result 'update available'"
  cause: "do_check compared the release tag with /etc/e2631-version by string equality; the two formats ('v1.3' vs 'OpenWrt v1.7') never match, so every release looked like an update. There was no ordering at all"
  workaround: "version numbers are normalised (strip the label, keep the dotted digits) and compared component-wise as numbers (1.10 > 1.9); do_download additionally refuses a release that is not newer unless E2631_UPGRADE_FORCE=1, so the automatic path can no longer downgrade. Deployed live on the running box as well as in the source"
  note: 7 unit cases pass (v1.3<v1.7, v1.8>v1.7, equal, 1.10>1.9, 1.9<1.10, 1.7.1>1.7, 2.0>1.99.9)
- id: WIFI-UI-DISABLED-EARLY-BOOT
  severity: minor
  status: mitigated
  surface: wi-fi
  symptom: "after a flash the LuCI Wireless page shows both radios disabled for the first ~70 s; a user who logs in quickly enables them by hand (reported 2026-10-29 on v1.8.0)"
  verified: "yes - dmesg on the flashed unit: 'e2631-wifi-boot: automatic Wi-Fi initialization complete' at 69.4 s; a controlled repro (restore /rom/etc/config/wireless, delete the marker, run /sbin/e2631-wifi-boot) ends with all four sections disabled=0 and both APs broadcasting, so the automatic path is correct - it is only slow"
  cause: "the shipped /etc/config/wireless carries disabled=1 on purpose: netifd must not bring the radio up before e2631-wifi-eeprom (START=05) has extracted the caldata file from the **wifi** partition (JFFS2, 0x30000 bytes, chip id 0x7916) into /lib/firmware/mediatek/mt7916_eeprom.bin and e2631-wifi-load (START=95) has loaded mt7915e - note the tag partition is a different thing: it carries the factory SSID and the MAC nvmem cell (that race is the cold-bind hang). e2631-wifi-load is START=95 and e2631-wifi-boot waits DEFER=25 s before polling for the phys, provisioning and running wifi up"
  workaround: "wait ~70 s, or use the wired/WAN address meanwhile; enabling the radios by hand early is harmless because the boot script then finds the markers already correct. Shortening DEFER to ~10 s would bring the AP up around 50 s but narrows the safety margin against the cold-bind hang - not changed without serial-attached hardware runs"
- id: WIFI-PROVISION-HT20
  severity: major
  status: fixed
  surface: wi-fi rates
  symptom: 2.4G negotiated at most ~287 Mbit/s PHY (never the ~500 the vendor runs) and 5G lost 80 MHz rates - provisioning set NO htmode, and netifd falls back to HT20
  verified: "yes - the v1.4 e2631-wifi-ap provisioned channel/country only; netifd's mac80211 generator defaults to HT20 without an explicit htmode. The vendor's DBDC profile is 2x2 HE40 (574 Mbit/s PHY) for 2.4G"
  workaround: v1.5 provisions per band - 2.4G HE40 + noscan (the vendor's forced-40MHz behaviour), 5G HE80 - in both e2631-wifi-ap and the shipped /etc/config/wireless; the RF calibration itself was always the vendor's own /wlan/caldata blob (chip id 0x7916) handed over whole
  note: rate/RSSI A/B against the vendor unit needs a flash cycle and stays unchecked under the offline-only rule; the per-rate SKU tuning inside the vendor's mt7916.dbdc.*.dat profiles is not consumed by mt76 (those files were never pulled from the vendor box - only listed)
- id: WPAD-BASIC-DEFAULT
  severity: minor
  status: fixed
  surface: wi-fi features
  symptom: the image shipped wpad-basic-mbedtls (the DEFAULT variant), which has no 802.11r/k/v, no mesh, and no WPA3-SAE - P2-3's baseline was unreachable no matter the uci config
  verified: yes (no wpad line in the seed or DEVICE_PACKAGES; OpenWrt picks the default variant)
  workaround: v1.4 selects CONFIG_PACKAGE_wpad-mbedtls=y (selecting a variant suppresses the default); ieee80211k/v/r + SAE + mesh config is left to the user's own wireless setup
  note: roaming/mesh acceptance needs a second radio or client and stays unchecked under the offline-only rule
```

## WIFI-ASSOC-HARD-HANG

The one that decides everything else about Wi-Fi. A station completing association stops
the machine at a level that produces no report: the console goes silent mid-line, ARP
stops answering, and the only recovery is a power cycle. It is not a kernel panic, not an
oops, not an AER event, and it is not new - the three published packages are byte-identical
in the driver, the firmware blob and the bring-up script (`docs/02` section S.7), so no
release introduced it and no release can be blamed for it.

What has been ruled out with measurements: MPS/MRRS config-space differences from the
vendor system (identical), the proprietary-versus-mt76 driver question (the stock
`mt7916.ko` is MTK's own driver, not mt76, so a like-for-like comparison is not
available), and the firmware blob itself (the vendor's 2025-01-03 blob does not fix it).
What is still standing as a hypothesis: something about the first PCIe transaction the
chip issues on behalf of a newly associated station, on a bus where this SoC's L2 cache
has to be serialized for register reads. The staged plan for chasing it is in the task
list, and it is written to be one variable per flash cycle, because a flash cycle here
costs a power cycle if it goes wrong.

Practical consequence, and the reason the image behaves the way it does: the driver is not
loaded at boot. Bringing the radio up is two commands, run with the serial console
attached, and a failed experiment then costs a reboot rather than the box.

## DEVMEM-DROPPED and the instrumentation that depends on it

`CONFIG_DEVMEM` is asked for twice - in `target/linux/generic/config-6.18` and in the
target fragment - and the built config says it is not set. Nothing in the tree asks for
`n`, and `drivers/char/Kconfig` has it as a plain `bool` defaulting to on. The mechanism
that drops it is still unidentified, which is why this is listed as an open issue rather
than a solved one: the honest state is "we do not know, and a fragment edit written on the
assumption that it will work is a waste of a build".

The consequence is that `/sbin/e2631-fwstate`, which reads the MT7916's `MT_TOP_MISC`
register to answer "what is the firmware doing right now", cannot run in the shipped
image - it fails with `no /dev/mem`. `wsl/build-regprobe.sh` builds a module against
exactly the kernel this kit ships, and that module is the replacement: it reads the same
register from inside the kernel, where the address space is available.

## PACK-NEEDS-VENDOR-TEMPLATE

The packer copies the version header from a real package and rewrites the geometry and CRC
fields. That is enough to produce a file the vendor web page accepts, and it has been
accepted - but it means a stranger cannot pack without obtaining a vendor binary first,
which this repository will not provide or link.

Two things are worth knowing if that blocks you. The format is not secret: every field of
four official packages was decoded by recomputing CRC1 and CRC2 (`docs/01` section 2), and
`tools/make_fixture.mjs` already builds a self-consistent header from nothing, which is
what the slot tool's tests run against. So the synthetic route is plausible. What has not
been tested is whether the *page* accepts it: `upgradeKey1/2` (`0x1351/0x5211`) were the
same in all four packages, but the page also compares product and hardware strings, and we
have no data on what it refuses. If you try it, the failure is a rejected upload, not a
bricked board - and `tools/verify_pkg.mjs` will tell you what your header looks like before
you spend the attempt.

## SPI-NAND-PART-COVERAGE

One E2631 image uses the Sanechips SPI controller and the Linux SPI-NAND
manufacturer tables. The chip's JEDEC ID selects its geometry, ECC and OOB
operations. The E2631 partition and slot layout is shared by the 128 MiB
variants with 2 KiB pages and 128 KiB erase blocks.

| Chip or vendor identification | ID | OOB per page | Evidence |
|---|---|---:|---|
| FORESEE F35SQA001G | `cd:71` | 64 B | E2631 boot verified. Retest writes and extroot with the cache-load workaround. |
| HYF1GQ4UTACAE as identified by the original bootloader | `01:15` | 64 B | Earlier E2631 boot verified. Linux identifies this ID under SkyHigh. |
| Dosilicon DS35Q1GA | `e5:71` | 64 B | OpenWrt driver import. E2631 hardware verification pending. |
| Dosilicon DS35Q1GB | `e5:f1` | 128 B | OpenWrt driver import. E2631 hardware verification pending. |
| Dosilicon DS35M1GA | `e5:21` | 64 B | OpenWrt driver import for a 1.8 V chip. E2631 hardware and supply configuration unverified. |

The imported Dosilicon entries carry distinct ECC settings for Q1GA and Q1GB
(`4/512` and `8/512`). The original firmware's chip table includes other
families. Use `wsl/vendor-flash-table.sh` and the actual board's boot log to
compare IDs, then verify page geometry, OOB layout, factory bad-block handling
and erase/program/readback on each added part.

## USERDATA-DEFAULT-ADOPT (v1.9 behaviour change)

On 2026-11-30 an E2631 running the Wi-Fi offload build reached OpenWrt on
slot 1 after the first-boot `userdata` initialization failed. UBI reported
write and erase errors (`-EIO`), exhausted its reserved blocks and detached
`mtd10`. The system used the internal JFFS2 overlay and SSH was available.
The first recovery build defaulted `e2631.storage.autoadopt` to `0` while
the NAND write failure was under investigation.

On the same unit, the U-Boot 2013.04 `nand bad` list contained 303 of the 376
`userdata` blocks. The Linux `MEMGETBADBLOCK` scan returned 19 offsets, all
present in the U-Boot list. U-Boot raw OOB dumps of the first page of every
block reproduced the list exactly: bytes 0–1 were `00 00` on 303 blocks and
`ff ff` on the remaining 73. The 376 second-page OOB areas were all `ff`.
The Linux dump and U-Boot capture were taken at different times. At flash
offset `0x05f60000`, both captures have a valid EC header of the same image
sequence, with erase count 0 in the Linux dump and 1 in the U-Boot capture.
Two other sampled pages returned zeros in the earlier Linux dump and valid
EC headers in the U-Boot capture. The captures do not establish a simultaneous
driver disagreement or show that the marked blocks are physically defective.

An authorized recovery test on `0x04040000` saved all 64 pages and OOB first.
U-Boot erased the block, then successfully wrote and verified a 128 KiB test
pattern. A normal cleanup erase returned all 135168 data and OOB bytes to
`ff`. The `nand bad` list changed from 303 to 302 entries and only this
offset disappeared. The result establishes that this block could be reclaimed
in U-Boot and leaves the other marked blocks untested.

At the next boot, the old preinit hook attached `mtd10` even though the
internal fstab disabled extroot and `e2631.storage.autoadopt=0`. UBI found
302 bad blocks at attach, then its background worker failed to program PEB
10 (`0x04040000`) and marked it bad again. The serial log confirmed the chip
as FORESEE F35SQA001G (`cd:71`). The Sanechips target now carries OpenWrt's
FORESEE program-load reset workaround from the MediaTek target
([openwrt#17963](https://github.com/openwrt/openwrt/pull/17963)). Verify the
Linux write path on the affected unit before reclaiming additional blocks.

After the next sysupgrade attempt, U-Boot reported all 224 blocks of slot 1
as bad. Raw samples at the slot start, rootfs start and header address held
the same page from the new kernel. The previous `e2631-fwslot` retried a
failed block write at the next offset after marking the previous block bad,
which is incompatible with fixed payload offsets. The first write failure's
cause was not captured. Recovery erased only slot 1 in U-Boot and verified
all raw pages were erased. The kernel/rootfs body and then the version header
were written to their fixed addresses and verified byte for byte. U-Boot
booted slot 1, LuCI and both radios came up, and `userdata` stayed detached.
The host-side fix makes the flasher stop at the first required erase or
write failure and preserves the existing bad-block markers.

On the recovered FORESEE unit, the Linux MTD driver with the cache-load
workaround passed an explicitly authorized test of unmarked userdata PEB 2
(`0x03f40000`). All 128 KiB matched the written pattern. A cleanup erase
returned the data and OOB to `ff`. The complete 303-entry bad-marker list
was unchanged and both firmware slots still verified. This test covered one
unmarked block on this unit. Previously marked userdata blocks still need
individual checks before reuse.

The current development build enables first-boot initialization of blank
`userdata` again. It attaches recognized UBI data without reformatting it
and leaves unrecognized data alone. OpenWrt keeps existing NAND markers.
Normal UBI retirement in `userdata` remains volatile. The offline initializer
can persist a confirmed failure after a second full-block test, and rejects
operations outside `userdata`. Development patches 041 and 042 address
S35ML01G301 cache loads, G3 marker positions, and userdata program readback.
See [issue #20 and the recovery procedure](nand-marker-recovery.md).
These changes still require E2631 hardware validation. The updater skips marked
padding or tail blocks while preserving the checked payload and fixed
version-header offsets. A marked required block stops it before erasure.

In v1.9 the 47 MiB userdata partition was adopted by default: at boot the
activation gate (`/etc/init.d/e2631-userdata`) formats an unformatted volume
automatically, copies the live internal-overlay configuration onto it, and
enables the extroot fstab entry - `/overlay` moves to the ~35 MiB volume on
the boot after that.  Verified: yes (design + the v1.8 on-box format test;
the migration path reuses the same tar copy).  The safety rules that made
v1.8 refuse to boot-format are kept as the checks the gate passes to
`e2631-userdata-init --apply`: partition found by NAME, window >= 0x3f00000
behind both slots, a formatted volume is never re-formatted.

Opt-out: `uci set e2631.storage.autoadopt='0'; uci commit e2631` restores the
v1.8 manual flow (`/sbin/e2631-userdata-init --apply` by hand, internal
jffs2 overlay stays in charge).  Recorded as a behaviour change, not a bug:
v1.8 deliberately disabled this ("booting can never format anything"), and
the opt-out is the escape hatch for anyone who relied on it.

## CALDATA-HOOK-MOUNT-RETRY

The caldata hotplug hook (`11-mt76-caldata`) mounts the wifi partition's
JFFS2 to extract `caldata`; a retry after a first pass that failed mid-way
hit `mount: Resource busy` on the mount left behind (observed on the mt76
comparison line, 2026-11-03).  status: fixed - the hook reuses an existing
mount at its own directory instead of dying.

## WAN6-RELAY-NOTE

When the upstream router does not delegate a prefix (observed behind a
vendor E2631 upstream, 2026-10-29 on the ffe line), IPv6 on the LAN needs
odhcpd relay mode: `dhcp.wan6` master=1 + the three `dhcp.lan` relays +
`network.wan6.sourcefilter='0'`, then a runtime default route without the
`from` constraint.  Not shipped enabled: it depends on the ISP/upstream
behaviour.  Record of the ffe-full line's fix, kept for reference.

## NPU-KERNEL-CONTAMINATION (the 646a35ab brick, corrected attribution)

The v1.9.0 preinit-architecture build (646a35ab, 2026-11-04) soft-reset in a
loop: cspboot verified kernel+fs, printed "Starting kernel ..." and died with
zero output - earlycon never printed, so no userspace (and no preinit script)
ever ran.  The first attribution ("the preinit environment wedges", native
revert 436ed59) was wrong.

Verified cause: the build/ kit clone sat on the npu research branch, whose
overlay carries the never-device-validated zxnpu driver family (patches
037-041, five sources).  The kernel configs of the two v1.9.0 builds differ by
exactly five lines - CONFIG_ZX_NPU/ZX_NPU_AUDIT/ZX_NPU_IDM/ZX_NPU_PPE/
ZX_CSP_WLAN=y (+8.8 KB kernel) - all present in the hanging build (646a35ab),
absent in the booting one (d96a7cc2, whose kernel only escaped because it was
a stale pre-v1.9 artifact from the missed-apply cycle).

Fixed 2026-11-07: build/ switched to the v1.9-wip checkout, the WSL tree
decontaminated (five driver sources, five patches, the five config lines,
README.vendor-fw, kernel+rootfs build dirs), and the npu branch archived as
tag archive/npu before deletion.  Rule: a v1.9 build may only run from a
checkout whose overlay/seed contain no zxnpu content - verify by diffing
config-6.18 against out/build-20261104-001833/config-6.18 (the last good one).

## USERDATA-EXTROOT-TAKEOVER (mechanism, closed at source level)

Why the adoption boot cannot switch /overlay: the rcS gate (START=11) runs
after fstools' mount_root already pivoted the jffs2 - and the jffs2 upper of a
live overlayfs cannot be swapped out under it.  The takeover therefore belongs
to the NEXT boot, and the code path for it exists and is safe:

  preinit_main:  79_e2631_userdata reads the internal JFFS2 fstab on a
                 read-only mount, then attaches UBI only if that fstab
                 enables the userdata extroot (79 < 80, so /dev/ubi0_0
                 exists before mount_root);
  80_mount_root: mount_root start -> mount_extroot("") (libfstools/extroot.c)
                 forks /sbin/block extroot (block.c main_extroot), which mounts
                 rootfs_data (jffs2) at /tmp/jffs_cfg and reads THAT copy of
                 /etc/config/fstab - the one the gate flipped to enabled=1;
  block.c:       the e2631_extroot mount (target=/overlay -> m->overlay=1) is
                 matched in the probe cache by basename ("ubi0_0"; cache_load
                 globs /dev/ubi[0-9]*), mounted at /tmp/extroot/overlay, moved
                 to /overlay and fopivot'ed - the UBIFS becomes the overlay
                 upper.  A volume without a UBIFS superblock fails blkid probe
                 and falls back to the internal jffs2, so the boot can still
                 never auto-format anything.

The earlier "fstools never picked the volume" conclusion (native 436ed59) was
drawn from the adoption boot only; no boot with a formatted volume + enabled=1
ever completed before the brick.  Measured fixed (2026-11-07, on-device):
after the preinit mknod fix the probe hits ubi0_0 at t=11s, "mount_root:
switched to extroot" at t=11.3, and /overlay = /dev/ubi0_0 ubifs with the
migrated configuration - config loss zero, across repeated flash cycles.
status: fixed.
