# CEVA BTDM hal module — Zephyr porting layer

This Zephyr module wires the vendored **CEVA RivieraWaves BT5.2** controller
source tree (by default the sibling workspace path
`../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/`)
into the Zephyr build, so that the Zephyr Bluetooth Host can drive the
**OpenTitan `hw/ip/ceva_btdm`** IP block.

Set `CEVA_BT52_ROOT` or pass `-DCEVA_BT52_ROOT=/path/to/CEVA_BT5.2` when the
CEVA drop is not next to this Zephyr tree.

## Layout

```
modules/hal_ceva_btdm/
├── zephyr/
│   ├── module.yml      Zephyr module metadata
│   ├── Kconfig         Top-level Kconfig (CONFIG_BT_CTLR_CEVA_BTDM, …)
│   └── CMakeLists.txt  Pulls CEVA sources via sourcelist.txt and adds
│                       the porting/ adapter
├── cmake/
│   └── sourcelist.cmake  ceva_add_sourcelist() helper
├── porting/
│   ├── include/ceva_port.h
│   ├── ceva_port_init.c   top-level bring-up
│   ├── ceva_port_ke.c     ke scheduler thread
│   ├── ceva_port_irq.c    PLIC line wiring (13 lines)
│   ├── ceva_port_time.c   rwip_time_get() fallback
│   ├── ceva_port_mem.c    ke_mem heaps
│   ├── ceva_port_rng.c    rwip_rand() -> Zephyr entropy
│   ├── ceva_port_log.c    LOG_MODULE_REGISTER + assert sink
│   ├── ceva_port_em.c     EM_BASE_ADDR / REG_BTDM_BASE_ADDR mapping
│   ├── ceva_port_eif.c    Virtual EIF for HCI bridge (no UART)
│   ├── ceva_port_platform.c Reference board/platform weak shims
│   ├── ceva_port_rf_params.c BTIPT RF flash parameter backend
│   └── ceva_port_nvds.c   In-RAM NVDS (settings hookup TODO(toto))
├── scripts/
│   └── gen_btipt_rf_blob.py Converts CEVA BTIPT .mem files to flash blobs
└── doc/README.md       (this file)
```

## Driver and sample

* HCI driver:  `drivers/bluetooth/hci/hci_ceva_btdm.c`
* Sample:      `samples/bluetooth/hci_ceva_btdm/`
* DT binding:  `dts/bindings/bluetooth/lowrisc,ceva-btdm.yaml`

## Phase-4 status (2026-04)

Current integration contains the Zephyr HCI driver, virtual EIF bridge,
OpenTitan MMIO/IRQ porting layer, DTS binding/nodes, sample, BTIPT RF
parameter blob generation, and build validation. Full controller builds still
require CEVA's proprietary register-autogen headers under
`modules/hal_ceva_btdm/controller/include/autogen/`.

Classic SCO/eSCO is configured at the CEVA-supported boundary: the Zephyr port
supplies NVDS defaults that route old-style HCI synchronous connections to the
controller PCM block. The current Zephyr host stack has no generic SCO payload
buffer path, and the current OpenTitan wrapper keeps CEVA PCM pins internal, so
end-to-end HFP voice still depends on promoting those PCM signals to a board
codec/audio interface.

See `IMPLEMENTATION_REPORT.md` for the full implementation report, hardware /
software boundary, and bring-up notes.

Known TODOs:

* `ceva_port_nvds.c` — wire to Zephyr `settings` (NVS/FCB backend)
  instead of the in-RAM stub.
* `ceva_port_clkrst.c` — replace the current best-effort no-op path with
  real OpenTitan clock/reset drivers once those bindings are available.
* `ceva_port_platform.c` — wire RF sysclk, platform reset, and optional ISO
  data path once the OpenTitan hardware register contract is available.
* OpenTitan CEVA BTDM wrapper — promote PCM pins/clocking out of the current
  tie-off when Classic HFP voice needs real playback/capture.
* Keep CEVA BTIPT `.mem` images in the CEVA hardware drop; CMake converts them
  into the flash layout consumed by vendor `rf_btipt.c` during full-controller
  builds.
