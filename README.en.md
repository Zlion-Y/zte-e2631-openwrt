# OpenWrt for the ZTE ZXHN E2631

[中文](README.md) · [Firmware download](https://github.com/Zlion-Y/zte-e2631-openwrt/releases/tag/v1.9.1)

An OpenWrt port for the ZTE ZXHN E2631 (ZX279128S). v1.9.1 is a migration pre-release. The candidate was tested on a unit with FORESEE F35SQA001G NAND. Check the model and [SPI-NAND variant](docs/known-issues.md#spi-nand-part-coverage) before flashing.

> [!WARNING]
> **Flashing risks.** Flashing may prevent the router from booting, erase settings or data, or require serial recovery. Behavior can vary by hardware and NAND variant.
>
> **Disclaimer.** The project and firmware are provided as is, without warranty. You flash and use the firmware at your own risk. See [LICENSE](LICENSE) for the limitation of liability.

## Hardware

| Component | Specification |
|---|---|
| CPU | ZTE ZX279128S, dual-core Cortex-A9 at 1 GHz |
| Wi-Fi chipset | MediaTek MT7916AN + MT7976DN, dual-band Wi-Fi 6 |
| ROM | 128 MiB SPI-NAND |
| RAM | 256 MiB DDR2 |

## Support status

| Feature | Status | Details |
|---|---|---|
| Wired IPv4 / IPv6 | ✅ Forwarding works | One Gigabit WAN and three Gigabit LAN ports. IPv4 supports PPE hardware offload. The CPU forwards IPv6. |
| Wi-Fi hardware acceleration | ⚠️ Partial offload | Defaults to HE40 on 2.4 GHz and HE80 on 5 GHz. PPE/IDM accelerates eligible IPv4 traffic. The 5 GHz routed test reached about 880–890 Mbps. [Wireless test results](docs/wifi-accel.md) |
| CPU forwarding | ✅ Available | The CPU handles IPv6 and Wi-Fi TCP upload payloads. Gigabit throughput with CPU forwarding alone is still unverified. |
| Dual slots and extended storage | ✅ Tested | Two 28 MiB firmware slots. After initialization and extroot setup, the 47 MiB `userdata` partition mounts as UBIFS at `/overlay` on the next reboot. |

## Installation and rollback

1. Back up your settings and files on extended storage. Have serial recovery available.
2. **On v1.9.0, stop using its online updater and in-system upgrade.** Scan both firmware slots with the release's `e2631-nand-audit --scan`. If the target slot has no bad-block markers, boot the stock firmware and upload the new `.bin` through `supgrade`. If the target slot has markers, investigate it before flashing.
3. A fresh installation uses `192.168.50.1`. Set management and Wi-Fi passwords on first login. To return to stock, verify that the stock slot is intact, run `e2631-fwslot switch`, and reboot.

[Release notes](docs/relnotes-v1.9.1.md) · [Bad-block audit and recovery](docs/nand-marker-recovery.md)

If extroot is enabled and its prerequisites are met but `/overlay` still fails to mount read-write on the second boot, report a firmware bug. Existing bad-block markers are preserved. Verify suspected false markers before recovering individual blocks. USB is disabled.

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
