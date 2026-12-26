# OpenWrt for the ZTE ZXHN E2631

[中文](README.md) · [V1.9.4 firmware](https://github.com/Zlion-Y/zte-e2631-openwrt/releases/tag/v1.9.4) · [Release notes and test results](docs/relnotes-v1.9.4.md)

An OpenWrt port for the ZTE ZXHN E2631 (ZX279128S). V1.9.4 provides images for the stock upgrade page and in-place OpenWrt upgrades. Extended-storage recovery was tested on FORESEE `cd:71` and SkyHigh `01:15` SPI-NAND units. [Flash coverage and pending tests](docs/nand-128m-coverage.md)

> [!WARNING]
> **Flashing risks.** Flashing may prevent the router from booting, erase settings or data, or require serial recovery. Behavior can vary by hardware and NAND variant.
>
> **Disclaimer.** The project and firmware are provided as is, without warranty. You flash and use the firmware at your own risk. See [LICENSE](LICENSE) for the limitation of liability.

## Hardware

| Component | Specification |
|---|---|
| CPU | ZTE ZX279128S, dual-core Cortex-A9 at 1 GHz |
| Wi-Fi chipset | MediaTek MT7916AN + MT7976DN, dual-band Wi-Fi 6 |
| ROM | 128 MiB SPI-NAND or [128 MiB parallel NAND](docs/nand-parallel-coverage.md), depending on the hardware revision |
| RAM | 256 MiB DDR |

## Support status

| Feature | Status | Details |
|---|---|---|
| Wired IPv4 / IPv6 | ✅ Forwarding works | One Gigabit WAN and three Gigabit LAN ports. IPv4 supports PPE hardware offload. The CPU forwards IPv6. |
| Wi-Fi hardware acceleration | ⚠️ Partial offload | Defaults to HE40 on 2.4 GHz and HE80 on 5 GHz. PPE/IDM accelerates eligible IPv4 traffic. The 5 GHz routed test reached about 880–890 Mbps. [Wireless test results](docs/wifi-accel.md) |
| CPU forwarding | ✅ Available | The CPU handles IPv6 and Wi-Fi TCP upload payloads. Gigabit throughput with CPU forwarding alone is still unverified. |
| Dual slots and extended storage | ✅ Tested | Two 28 MiB firmware slots. The router can fall back to internal JFFS2 if the 47 MiB `userdata` volume fails to mount. `e2631-userdata-init --rebuild` verifies each block offline and rebuilds UBIFS. |

## Installation and rollback

1. Back up your settings and files on extended storage. Have serial recovery available.
2. The recommended path is to boot stock firmware and upload `stock-web.bin` through `supgrade`. Compatible OpenWrt builds can preflight and upload `unified.bin` as described in the release notes. **Use the stock upgrade page on v1.9.0.** Investigate any bad-block markers in the target slot's firmware write area before flashing.
3. A fresh installation uses `192.168.50.1`. Set management and Wi-Fi passwords on first login. To return to stock, verify that the stock slot is intact, run `e2631-fwslot switch`, and reboot.

[Read before flashing](docs/relnotes-v1.9.4.md#刷机必读) · [Bad-block audit and recovery](docs/nand-marker-recovery.md)

`--rebuild` erases the entire 47 MiB partition. Back up readable files and boot from the writable internal JFFS2 overlay before running it. USB is disabled.

## Build

On Linux or WSL, run `make bootstrap`, `make check`, and `make build`. See [BUILD.md](BUILD.md) for dependencies and packaging, and [NOTICE](NOTICE) for third-party materials.

## Acknowledgements

- [@xdqi](https://github.com/xdqi) (Sheldon Qi) — PPPoE hardware forwarding, coherent DMA for Wi-Fi, and IDM offload. [PR #4](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/4) · [PR #5](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/5) · [PR #6](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/6)
- [@ghahramani](https://github.com/ghahramani) — H3600 port and the Sanechips build base. [OpenWrt PR #25469](https://github.com/openwrt/openwrt/pull/25469)
- [@tigaotg](https://github.com/tigaotg) — on-device work on Wi-Fi startup, PL310, and UBIFS extroot. [PR #1](https://github.com/Zlion-Y/zte-e2631-openwrt/pull/1)
- [@zwzzrl](https://github.com/zwzzrl) — WAN port selection, IPv6 forwarding, and PPE investigation.
- [@zwthys-cyber](https://github.com/zwthys-cyber) — upgrade verification and CI.
- [@cubingmucus998](https://github.com/cubingmucus998/zte-zx279128s-recon) and [@cnjn](https://github.com/cnjn) — device tree, partition layout, and related driver research.
- The OpenWrt, Linux, and mt76 maintainers.
