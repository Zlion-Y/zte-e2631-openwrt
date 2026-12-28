# ZWRT for the ZTE ZXHN E2631

[中文](README.md) · [Release notes and test results](docs/E2631-release-notes.md) · [OpenWrt archive](https://github.com/Zlion-Y/zte-e2631-openwrt/tree/archive/openwrt)

A ZWRT port for the ZTE ZXHN E2631 (ZX279128S), based on ZWRT 25.12 Snapshot and Linux 7.3.10. It uses the upstream LuCI layout and Design theme. The 47 MiB extended storage was tested on FORESEE `cd:71` and SkyHigh `01:15` SPI-NAND units. [Board and flash details](docs/E2631-ZWRT.md)

> [!WARNING]
> **Flashing risks.** Flashing may prevent the router from booting, erase settings or data, or require serial recovery. Behavior can vary by hardware and NAND variant.
>
> **Disclaimer.** The project and firmware are provided as is. You flash and use the firmware at your own risk.

## Hardware

| Component | Specification |
|---|---|
| CPU | ZTE ZX279128S, dual-core Cortex-A9 at 1 GHz |
| Wi-Fi chipset | MediaTek MT7916AN + MT7976DN, dual-band Wi‑Fi 6 |
| ROM | Two 128 MiB SPI-NAND variants tested. Other variants and 128 MiB parallel NAND still need hardware testing. |
| RAM | 256 MiB DDR, with device-tree DMA reservation for PPE and IDM. |

## Support status

| Feature | Status | Details |
|---|---|---|
| Wired IPv4 / IPv6 | ✅ Tested | One Gigabit WAN and three Gigabit LAN ports. IPv4 supports PPE offload. The CPU forwards IPv6. PPPoE and upstream IPv6 with and without DHCPv6-PD were tested. |
| Wi-Fi hardware acceleration | ⚠️ Partial offload | MT7916 dual HIF uses the second PCIe path for 5 GHz TX19. PPE and IDM offload eligible IPv4 traffic. Basic traffic tests passed on both bands. Dedicated 2.4 GHz throughput and latency tests are pending. |
| Dual slots and extended storage | ✅ Tested | Two 28 MiB firmware slots. The expanded layout has 15.5 MiB of internal JFFS2 on the tested unit. The separate 47 MiB `userdata` volume mounts at `/mnt/userdata`. Internal JFFS2 remains available if that mount fails. |
| Wired Mesh | ✅ Tested | ZMesh is included. The E2631 joined an SR7010 as a wired node and received configuration for both bands. |
| Device monitoring | ✅ Available | SoC temperature and CPU usage are available. The default software connection-tracking limit is 32,768 entries. |

## Installation and rollback

1. Back up your settings and extended storage, and have serial recovery available. Start a fresh installation from an intact E2631 stock system. Devices running the earlier OpenWrt port should return to stock first. See the release notes for the status of the stock web installer.
2. For in-place updates on ZWRT, use the matching native `sysupgrade.tar` and run `sysupgrade -T -n` first. Use `initramfs.uImage` for temporary boot over serial and TFTP.
3. A fresh installation uses `192.168.1.1`. If the upstream router uses the same address, disconnect WAN before opening LuCI and changing the LAN subnet. To return to stock, verify that the other slot holds intact stock firmware, then use the stock rollback entry in LuCI’s System menu.

[Read before flashing](docs/E2631-release-notes.md#刷机必读) · [Upgrades and storage recovery](docs/E2631-ZWRT.md#验收)

`e2631-userdata-init --rebuild` erases the entire 47 MiB partition and checks it block by block. Back up readable files and boot from the writable internal JFFS2 overlay before running it.

## Build

On Linux or WSL, update and install the feeds, select `zx279128/generic/zte_zxhn-e2631`, and build. Select extra packages with `scripts/configure-firmware.py` or `make menuconfig`. [Local build steps](docs/E2631-ZWRT.md#标准构建) · [ZWRT upstream](https://github.com/fxfall/ZWRT/tree/next)

## Acknowledgements

- [@xdqi](https://github.com/xdqi) (Sheldon Qi) — PPPoE hardware forwarding, coherent DMA for Wi-Fi, and IDM offload. [PR #4](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/4) · [PR #5](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/5) · [PR #6](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/6)
- [@ghahramani](https://github.com/ghahramani) — H3600 port and the Sanechips build base. [OpenWrt PR #25469](https://github.com/openwrt/openwrt/pull/25469)
- [@tigaotg](https://github.com/tigaotg) — on-device work on Wi-Fi startup, PL310, and UBIFS extroot. [PR #1](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/1)
- [@zwzzrl](https://github.com/zwzzrl) — WAN port selection, IPv6 forwarding, and PPE investigation.
- [@zwthys-cyber](https://github.com/zwthys-cyber) — upgrade verification and CI.
- [@cubingmucus998](https://github.com/cubingmucus998/zte-zx279128s-recon) and [@cnjn](https://github.com/cnjn) — device tree, partition layout, and related driver research.
- The OpenWrt, Linux, and mt76 maintainers.
- The upstream ZWRT maintainers and contributors.
