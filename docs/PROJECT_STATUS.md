# Kaiho project status

**Last updated:** 2026-12-02<br>
**Target:** Xiaomi POCO M5 (`rock` / `stone`), MediaTek MT6789 / Helio G99<br>
**Overall state:** Experimental bring-up; Linux is not booting yet.

## Booting status

| Stage | Status |
| --- | --- |
| Signed WRAP loads Kaiho as BL33 | Working |
| LK early initialization and on-screen diagnostics | Working; tested without panic or boot loop |
| UFS link startup | **Failing** at `DME_LINKSTARTUP` |
| UFS peer access / UTP storage reads | Not reached by the current init-only tests |
| Linux kernel handoff | Implemented, but not reached or validated |
| Linux userspace / root filesystem | Not reached |

Do not describe the device as booting Linux. The verified result is Kaiho
running through early LK initialization; storage and OS boot remain blocked.

## Latest device evidence

The latest tested init-only WRAP was
`rock-kaiho-ufs-stock-no-xoufs-clk-cg-init-only-test.bin` (SHA-256
`c96caaf338e822a38a95169cdc36c3e433c57eed907db3af6eb13aff3ad4a4e1`). It
still failed at UIC command `0x16` (`DME_LINKSTARTUP`), with `HCS=0x8`,
`IS=0x4`, no UIC completion, and no device-present indication. The stock
default DME setup completed without reported errors (`pre=s1 v0 f=0 rc=0`).
The MTK probe showed:

```text
before init:        0x21100001  -> VS_LINK_UP,   VS_HCE_BASE
after HBA enable:  0x15500081  -> VS_LINK_DOWN, VS_HCE_BASE
after LINKSTARTUP: 0x15500081  -> VS_LINK_DOWN, VS_HCE_BASE
```

This confirms the link remains DOWN after LINKSTARTUP; it was already DOWN at
the post-HBA checkpoint. Relative to the prior candidate with the XOUFS bit-7
write enabled, only probe bit 7 changed (`0x15500001` to `0x15500081`); its
meaning is not decoded by the available source, while the link-state and HCE
fields are unchanged. The three Linux-derived host-reset domains were disabled
(`host=skip`), while the device-reset SMC returned `0/0`.

The candidate was compiled with the XOUFS write disabled. Its short
`xoufs bit7=skip` status uses the same transient framebuffer row later reused
by `link_startup cmd`, so it is absent from the user's final captured rows.
That omission does not change the tested build configuration.

Other tested platform state is already good:

- MTK UFS/AES clocks and the UniPro tick gate are enabled.
- REFCLK request/acknowledge reads `3`.
- VEMC is enabled and its power-good/QI status is set.
- Repeated host-reset, device-reset, timing, pre-link, and retry variations
  have not recovered `DME_LINKSTARTUP`.

These are measured constraints, not proof that the peer was usable before the
cold-init sequence.

## Stock-LK sequence finding

The retained stock-LK trace shows that the branch at `0xffff000050f311a4`
skips an optional pre-link block when its BSS flag is zero, but still performs
an unguarded default sequence after HCE setup and before `DME_LINKSTARTUP`:

1. Read `VS_SAVEPOWERCONTROL`, clear bit 6, and write it back.
2. Set `PA_SCRAMBLING` (`0x1585`) to zero.
3. Read `VS_SAVEPOWERCONTROL`, clear bits `0x0d`, and write it back.
4. Read `VS_DEBUGCLOCKENABLE`, set bit 5, and write it back.

Kaiho's prior `KAIHO_UFS_VENDOR_PRELINK=0` test skipped all four operations;
it was therefore not an exact stock-default comparison. The `=1` path also
performed extra UniPro power-down, local TX LCC, and MTK power-tune writes.
Those differences mean the prior pass/fail results do not rule out the
stock-default sequence.

Kaiho now has a separate `KAIHO_UFS_STOCK_PRELINK` path that reproduces the
four unguarded operations in trace order, with the extra vendor writes
controlled separately. The signed-WRAP init-only test ran these operations
successfully but left the probe DOWN and `DME_LINKSTARTUP` failing. Thus this
sequence alone is insufficient. The stock helper uses the same legacy
device-reset SMC as Kaiho, and its post-HBA direct PHY timing and default DME
operations are now represented in the init-only path.

The retained Ghidra trace shows one concrete extra write in Kaiho:
`ufs_hce_enable_once()` sets bit 7 of UFSHCI+`0x140` (`XOUFS_CTRL`) before HCE.
The stock LK image has no references to UFSHCI+`0x140`; its HCE/device-reset
helper and post-HBA timing/DME sequence do not make this write. A focused
init-only comparison disabled the write while leaving the rest of the
functional sequence unchanged. It did not recover LINKSTARTUP. Do not repeat
the XOUFS test; the write is not a sufficient explanation for the failure.

## XOUFS comparison result

`rock-kaiho-ufs-stock-no-xoufs-clk-cg-init-only-test.bin` is the next
tested init-only comparison (SHA-256
`c96caaf338e822a38a95169cdc36c3e433c57eed907db3af6eb13aff3ad4a4e1`, 2,792,544
bytes). User report: `pre=s1 v0 f=0 rc=0`, `link=-2`, UIC phase 3 / `IS=4`,
`HCS=8`, `UECPA=0x80000010`, with the same zero remaining UEC fields as the
prior test. The status confirms that disabling the write did not help. This
image stops before UTP or Linux handoff.

## Next candidate (built, not yet tested)

`rock-kaiho-ufs-stock-no-xoufs-pre-hba-peer-probe-init-only-test.bin` is an
init-only diagnostic candidate (SHA-256
`d3f783e17c52e5b8e82806b64f55a36a51f6a17d437a9510ff38a10aacf30e52`, 2,792,544
bytes). It adds three `DME_PEER_GET` reads before any HBA or reset change,
only when the inherited HCE and UIC command-ready bits are set. It captures
pre-probe HCS/HCE/IS and reports the per-attribute UIC results and values.
These are peer attribute reads, not PA writes; the existing cold-init path
then continues unchanged and the test stops before UTP/Linux handoff.

Expected diagnostic rows:

```text
L pre-peer h=<HCS>/<HCE> is=<IS> m=<mask>
L pre-peer rc=<pwr>/<tx>/<rx>
L peer val=<pwr>/<tx>/<rx>
```

In `m`, bit 2 means `PA_PWRMODE` read succeeded, bit 1 `PA_TXGEAR`, and bit 0
`PA_RXGEAR`; `m=7` means all three peer reads completed successfully. If the
readiness gate is false, the candidate reports `pre-peer skip` and continues
without issuing the commands.

## Completed

- [x] Added the MT6789 target, platform initialization, ARM64 support, timer,
  interrupt controller, UART, and diagnostic framebuffer path.
- [x] Stabilized Kaiho's signed-WRAP BL33 execution through early
  initialization.
- [x] Implemented the experimental UFS host and Linux boot pipeline, including
  Android boot/vendor-boot parsing, gzip handling, DTB staging, and the
  MediaTek kernel handoff path.
- [x] Added bounded UFS initialization and error reporting so failed init
  aborts before issuing a UTP doorbell.
- [x] Compared stock LK/BL2, Xiaomi kernel, and MTK U-Boot behavior; documented
  tested artifacts and rejected hypotheses in the investigation notes.
- [x] Confirmed UFS clock gates, REFCLK, and VEMC state through read-only
  diagnostics.
- [x] Added an opt-in MTK `REG_UFS_PROBE` snapshot with before/after-HBA/link
  checkpoints; debug mode defaults off.

## TODO

- [ ] Determine whether the initial MTK `VS_LINK_UP` probe corresponds to a
  reachable device peer by capturing HCS/HCE and performing guarded,
  read-only `DME_PEER_GET` probes before HBA/reset changes. Do not infer peer
  reachability from the debug probe alone.
- [ ] Verify device-side peer DME reads after link startup.
- [ ] Verify zero-data UTP command and `boot_a` reads; diagnose descriptor or
  transfer issues only after the peer is reachable.
- [ ] Validate the existing kernel/DTB staging and ATF handoff on-device.
- [ ] Boot the intended Linux userspace and document recovery/rollback.

## Build and test constraints

- The normal source build writes raw `lk.bin` beneath
  `build-mt6789-rock_kaiho/`; **never flash raw `lk.bin`**.
- For this device, use only the correct signed WRAP combo made from the stock
  LK container with the project packaging procedure. Never flash
  `preloader_rock.bin`.
- Preserve stock LK and both slot backups. Do not use the root `lk.img` combo
  container as a flat executable.
- Init-only UFS candidates stop before UTP/Linux handoff. They are diagnostics,
  not bootable Linux images.
- Keep candidate SHA-256 values with test reports and do not reflash failed
  candidates unchanged.

## Useful references

- [POCO M5 device tree](https://github.com/picasso09/device_xiaomi_rock)
- [Xiaomi kernel source, `rock-u-oss`](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/rock-u-oss)
- [MTK G99 U-Boot reference](https://github.com/mnnoee/u-boot-mtk-g99)
- [Little Kernel upstream](https://github.com/littlekernel/lk)
