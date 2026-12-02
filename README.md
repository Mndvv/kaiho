# 🏳️ Kaiho かいほう

Kaiho is an experimental Little Kernel port for the Xiaomi POCO M5 (`rock` /
`stone`), based on the MediaTek MT6789 (Helio G99). The goal is to replace the
device's LK stage and eventually boot a headless Linux system from UFS.

> **Status: bring-up only.** Kaiho runs as BL33 through early platform
> initialization and displays diagnostics, but it does **not** boot Linux yet.
> UFS `DME_LINKSTARTUP` fails before peer communication or storage transfers.
> See [Project status](docs/PROJECT_STATUS.md) before building or testing.

## What works

- The Kaiho image runs through LK early initialization on the device without a
  panic or boot loop when loaded through the project's signed WRAP path.
- ARM64 startup, exception reporting, interrupt/timer   support, and on-screen
  framebuffer diagnostics are integrated for the MT6789 target.
- The Linux boot flow is implemented: UFS boot-image reads, Android boot/vendor
  boot parsing, gzip kernel staging, DTB selection, and the MediaTek kernel
  handoff. This flow remains unverified on-device because UFS startup fails
  first.

## Current blocker

UFS link startup fails during `DME_LINKSTARTUP`: after HBA enable, the host
reports UIC error without completion or `DEVICE_PRESENT`. The latest
no-stage-color diagnostic captured the pre-HBA peer-read results:
`HCS=0x10f`, `HCE=1`, `IS=0`, `m=0`, `rc=8/8/8`, and values
`ffffffff/ffffffff/ffffffff`. UIC result 8 is `PEER_COMM_FAILURE`, not an
invalid-attribute response. The reads ran before this attempt's HBA/reset and
LINKSTARTUP: they show no peer communication at that snapshot, but do not
establish whether peer reads should succeed before LINKSTARTUP or explain why
the later startup fails. HCS and the MTK probe's decoded link-up field are not
proof that peer commands work. No tested build has reached a UTP storage
transfer or Linux handoff. The latest result and its implications are in
[project status](docs/PROJECT_STATUS.md); don't reflash the same diagnostic
unchanged.

## Build

Requirements:

- Linux build host
- GNU Make and standard build utilities
- Arm GNU Toolchain 14.2 for `aarch64-none-elf`

The local `build.sh` can download the toolchain if it is missing. To build the
WRAP-linked LK image for this device:

```bash
cd kaiho
export PATH="$PWD/arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf/bin:$PATH"
export CROSS_COMPILE=aarch64-none-elf-
export TOOLCHAIN_PREFIX=aarch64-none-elf-

make mt6789-rock_kaiho \
  KAIHO_BOOT_CHAINLOAD=0 \
  KAIHO_BOOT_LINUX=0 \
  DEBUG=1 \
  -j"$(nproc)"
```

The raw LK binary is written under `build-mt6789-rock_kaiho/`. **Do not flash
that raw binary.** The POCO M5 secure-boot flow requires the project's
device-specific signed WRAP packaging process using the correct stock combo
image. Never flash a preloader or treat the root `lk.img` combo container as a
flat LK executable.

`KAIHO_BOOT_LINUX=1` enables the experimental Linux boot flow; it is not a
working Linux boot option yet. UFS experiments are controlled by the
`KAIHO_UFS_*` variables in
[`target/mt6789-rock_kaiho/rules.mk`](target/mt6789-rock_kaiho/rules.mk).
Keep experimental reset and debug-probe settings explicit in test builds.
`KAIHO_UFS_MTK_XOUFS_CLK_CG=0` skips Kaiho's extra UFSHCI+0x140 bit-7 write
for the stock-LK comparison; the existing behavior remains the default.
`KAIHO_FB_CALIB=1` enables the retained framebuffer calibration/orientation
color tests; `KAIHO_FB_STAGE_DEBUG=1` enables colored execution-stage bands.
Both default to `0`. Keep `KAIHO_FB_MARKER=1` so framebuffer text, panic, and
fault diagnostics remain mapped and visible.

## Project notes

- [Project status, tested results, completed work, and TODOs](docs/PROJECT_STATUS.md)
- [Little Kernel upstream](https://github.com/littlekernel/lk)
- [POCO M5 device tree](https://github.com/picasso09/device_xiaomi_rock)
- [Xiaomi kernel source, `rock-u-oss`](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/rock-u-oss)
- [MTK G99 U-Boot reference](https://github.com/mnnoee/u-boot-mtk-g99)

This project remains experimental and device-specific. A successful LK
bring-up is not evidence that Linux, storage, or recovery paths are working.
