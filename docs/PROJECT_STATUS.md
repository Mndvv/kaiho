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
`rock-kaiho-ufs-stock-no-host-resets-link-probe-hba-snapshot-init-only-test.bin`
(SHA-256 `45366a257018e6c2db4e239f37be1f58ab24b4e1d7f478a6739e367268f960e3`).
It still failed at UIC command `0x16` (`DME_LINKSTARTUP`), with `HCS=0x8`,
`IS=0x4`, no UIC completion, and no device-present indication. The link state
probe showed:

```text
before HBA enable:  0x21100001  -> VS_LINK_UP,  VS_HCE_BASE
after HBA enable:   0x15500081  -> VS_LINK_DOWN, VS_HCE_BASE
after LINKSTARTUP:  clipped at the right edge of the display
```

The status renderer shows at most 44 characters; the previous diagnostic row
was one character too long. Its source format has since been shortened. The
fully visible HBA checkpoint establishes that the probe reports the link
DOWN before vendor pre-link or `DME_LINKSTARTUP`.

The three Linux-derived host-reset domains were disabled for this test
(`host=skip`), so they are not the cause. The HBA helper still stops HCE if it
is active, pulses device RST_n, and re-enables HCE. However, the stock-LK
reverse-engineering trace shows that stock LK also invokes its HCE/device-reset
helper before its own initial link-startup sequence. Therefore the DOWN state
after HBA enable is not by itself a root cause; compare the complete
post-HBA setup before changing reset behavior.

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
controlled separately. This is a source-backed next test, not a confirmed fix.
Built the init-only signed-WRAP candidate
`rock-kaiho-ufs-stock-default-dme-sequence-init-only-test.bin` (2,792,544
bytes; SHA-256
`e010e046327eec581e5c60bc01d793c17cf794a4e32ae643b4af97424ff9b4d6`).
The WRAP package was reproduced byte-for-byte, stock hashes and patches
verified, and the embedded LK payload checked against the build. It has not
been flashed; its outcome remains unknown.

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

- [ ] Device-test `rock-kaiho-ufs-stock-default-dme-sequence-init-only-test.bin`
  and record the screen output/hash.
- [ ] Identify and implement a source-backed UFS link-startup fix. Do not
  produce another reset-order or clock/rail guess.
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
