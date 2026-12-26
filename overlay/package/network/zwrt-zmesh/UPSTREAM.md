# ZWRT ZMesh for E2631

The controller, LuCI application, native agent and wireless backhaul helper
come from `fxfall/ZWRT` commit `30d5207483077881a8517de682aafde4ed3b160a`.
The upstream directories are `package/fxfall/zmesh`, `zmesh-agent` and
`zmesh-backhaul` under `package/fxfall`. The source carries GPL-2.0-only notices.

On the E2631, ZMesh starts disabled, with wired backhaul selected by default.
The native agent runs when Mesh is enabled and the device is assigned the
agent role. FTTR auto-adoption starts disabled. The image uses the
`/etc/config/zmesh` configuration.

The TP-Link module's bounded string copy keeps its existing truncation
behavior and builds with GCC's format-truncation diagnostic enabled.

The backhaul helper uses the netifd PHY MAC allocator on the E2631 build.
It releases the allocation when mesh0 is removed and supports the older
hostap API used by the imported ZWRT source.
