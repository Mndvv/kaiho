# Kaiho project status

**Last updated:** 2026-12-04<br>
**Target:** Xiaomi POCO M5 (`rock` / `stone`), MediaTek MT6789 / Helio G99<br>
**Overall state:** Experimental bring-up; Linux is not booting yet.

## Booting status

| Stage | Status |
| --- | --- |
| Signed WRAP loads Kaiho as BL33 | Working |
| LK early initialization and on-screen diagnostics | Working; tested without panic or boot loop |
| UFS link startup | Working (`DME_LINKSTARTUP` completes after `UIC_ERROR`) |
| UFS peer access / UTP storage reads | Working; boot/kernel/DTB reads succeed |
| Linux kernel handoff | SMC reaches ATF; `0xC2000115` is answered SMC_UNK (wrong id), fixed in the SIP-id test |
| Linux userspace / root filesystem | Not reached |

Do not describe the device as booting Linux. The verified result is Kaiho
running through early LK initialization and handing the kernel an image it
still fails to run to userspace.

## Build invariant: the link personality

`target/mt6789-rock_kaiho/rules.mk` has two link personalities, and only one of
them runs when packed into the `lk` partition:

| `KAIHO_BOOT_CHAINLOAD` | Linked at | Packed/flashed as |
| --- | --- | --- |
| `0` (default) | `0x50f00000` | WRAP combo, `fastboot flash lk` |
| `1` | `0x40000000` | boot.img v4 payload, `fastboot flash boot` |

A `CHAINLOAD=1` build packed into `lk` runs nothing at all — the panel shows no
rows and no kernel trace, which reads exactly like a dead image. That happened
twice, so:

- the flashable personality is the default; chainload has to be asked for;
- every build prints `kaiho personality: ...` as its first line;
- every image carries the personality string, checkable before flashing:

```sh
PATH=$PWD/arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf/bin:$PATH \
  make mt6789-rock_kaiho TOOLCHAIN_PREFIX=aarch64-none-elf- DEBUG=1 \
  KAIHO_BOOT_LINUX=1 KAIHO_BOOT_SLOT=1 KAIHO_BOOT_DIRECT=1 KAIHO_UFS_STOCK_INIT=1
strings build-mt6789-rock_kaiho/lk.bin | grep kaiho:personality
# kaiho:personality=lkpart 0x50f00000 fastboot-flash-lk
readelf -h build-mt6789-rock_kaiho/lk.elf | grep Entry
#   Entry point address:               0xffff000050f00000
```

A `lkpart` image must show entry `0xffff000050f00000`; a `chainload` image
shows `0xffff000040000000`. A stale `build-mt6789-rock_kaiho/config.h` cannot
bring the old default back: `config.h` is regenerated from the flags on every
build, so an unflagged build is always `lkpart`.

## SIP probe (2026-12-03, fourth candidate)

`rock-kaiho-ufs-sipid-test.bin` on device: row 11 `L smc c200 ret=ffffffff`
for `0xC2000200`, and **no** row for the `0xC2000115` fallback — so the modern
id is unregistered and the legacy call did not return (hang or accepted call
that never came back). The label bug: both ids print `c200`, since only the
top half was formatted.

**Candidate:** `rock-kaiho-ufs-sip-probe-test.bin` (SHA-256
`442f46d9246410fd9141554ecc2d1cf7c3b02e4bb4bad85ce21b786d1a48f39d`).
`mt_boot.c` now probes, one row each, in this order: `0x8200ff03`
(SIP_SVC_VERSION), `0x8200ff00` (SIP_SVC_CALL_COUNT), `0xC2000115`,
`0xC2000200` — labelled `L smc ver=… / cnt=… / 0115=… / 0200=…`.

Reading it: `ver`/`cnt` not `ffffffff` = MTK SIP is alive, so only the id is
wrong; `cnt` = 0 = no MTK SIP calls registered; all four `ffffffff` = SIP is
dead or filtered and LK must enter the kernel itself (no ATF handoff), which
needs an identity-mapped trampoline because LK's live MMU has no mapping for
the kernel's physical entry.

## SIP id (2026-12-03, third candidate)

Device evidence from `rock-kaiho-ufs-atf-checkpoint-test.bin` (slot b, the
`KAIHO_BOOT_CHAINLOAD=0` personality): the screen ends at `L DTB ready ->
booting` and shows the flow-returned row, so the SMC **came back**; with
`CHAINLOAD=0` LK then just idles ("stuck"). `L prv none` is expected there —
row 10 describes the *previous* boot, and no later boot happened.

Root cause candidate: the id. `0xC2000115` is the mt6795-era SIP; MTK ATF
registers the kernel-boot call as `MTK_SIP_KERNEL_BOOT_AARCH64 = 0xC2000200`
(`plat/mediatek/common/mtk_sip_svc.{c,h}`, AARCH32 `0x82000200`). An id that
is not in the handler table is answered with `SMC_UNK`, which is exactly the
return-into-LK behaviour seen.

**Candidate:** `rock-kaiho-ufs-sipid-test.bin` (SHA-256
`1959f07dbc590f9aa8d810b4ea190d49ec965a8a21081f08a75ffc6715a98a89`). `mt_boot.c`
now calls `0xC2000200` and, only if ATF answers `SMC_UNK`, retries the legacy
id once (a handled call consumes ATF's one-shot boot flag, so retries are only
safe on `SMC_UNK`). Both results are printed on the same boot — row 11/12
`L smc 0200 ret=...` — instead of relying on the SRAM record surviving, which
the preloader may rewrite at every boot.

Read the ret code: `ffffffff`/`fffffffe` = id not registered; `00000000` = ATF
handled it but did not jump (boot flag already consumed); anything else is
ATF's own error. If ATF now boots the kernel and the screen panics with
`FAR=0x40000000`, the next problem is that LK's live MMU has no identity
mapping for the kernel's physical entry (ATF resumes the kernel with LK's EL1
state; a plain SMC return does not reset TTBR0/TCR/SCTLR).

## ATF handoff checkpoint (2026-12-03, second candidate)

Device evidence from `rock-kaiho-ufs-initramfs-slot-b-test.bin`: the flow now
reports `L initrd 34M ok` and `L dtb arss ok` before `L DTB ready -> bootimg`
(spelling as displayed; the source string is `L dtb args ok`), i.e. both
ramdisks were read and `/chosen` was patched. The screen still blanked and the
device boot-looped, so the failure now happens at or after the ATF SMC.

What is still unknown: whether ATF took the kernel (SMC never returns; the
kernel then resets us) or ATF refused the SIP and returned to LK. The image
`rock-kaiho-ufs-atf-checkpoint-test.bin` (SHA-256
`4cd46a22059fc49ab236a74fbc8172e8a054aab5a30511f8a302e87c841cb213`) answers
that on screen with no UART: `mt_boot.c` writes an SRAM record
(`bc_handoff_put`, magic `HAND` at `0x0011d840`) as `cp=6` before the SMC and
`cp=7` with the SIP return code if the SMC comes back, and the next LK boot
shows it as `L prv cp=<n> arg=<hex>` (row 10).

- `L prv cp=6` -> ATF accepted; the kernel runs and resets before its console
  exists. Remaining suspects are then kernel-side, starting with the FDT.
- `L prv cp=7 arg=...` -> ATF refused the boot SMC; the fault is ours.

The same image fills the `atag,videolfb-*` template the shipped FDT carries
(garbage `fb_base`, `islcm_inited = 0`) with LK's scanout buffer
(`fb_base = 0xfe06c000`, `islcmfound = 1`, `islcm_inited = 1`), so if the
kernel does start, `console=tty0` can draw its log onto the panel.

Host check for that fixup: the exact `fdt_open_into` -> `bootargs` ->
`linux,initrd-start/end` -> `videolfb-*` -> `fdt_pack` sequence applied to the
device's own DTB returns 0 and `dtc` parses the result with the expected
values. Not yet tested on device.

## Earlier candidate (superseded by the run above)

Device evidence from `rock-kaiho-ufs-gpt-slot-test.bin`
(SHA-256
`34df464563b5558da118b398925aedb5c12ed9e2c43202a1e73622e6295361d1`):
`L slot: misc=b boot=b`, `L hdr a=ok b=ok`, `L boot_b parsed`,
`L kernel read ok`, `L inflating Image.gz`, `L inflated ok`, `L entry ready`,
`L DTB ready -> booting`, then a blank screen and a boot loop with an empty
`expdb`.

That image handed the kernel a kernel image, an FDT and nothing else. Two
things it never provided, both of which stock LK writes at handoff:

- **The initramfs.** Android's first-stage `init` lives in the `boot.img`
  ramdisk; the `vendor_boot` ramdisk carries the device modules and init
  hooks. The kernel only learns about them from `/chosen`. With no initrd it
  panics with "No working init found" long before any log is persisted, which
  matches the blank screen and the empty `expdb` (the shipped FDT also has no
  `ramoops` node, so `expdb` could not hold the log anyway).
- **The kernel command line.** The FDT in `vendor_boot` carries stock LK's
  default `chosen/bootargs` (`console=tty0 root=/dev/ram ... androidboot.hardware=mt6789`),
  with no `androidboot.slot_suffix`, so first-stage init would mount the wrong
  slot even with a ramdisk.

Measured from the device's own images (host-side): `boot.img` header v4,
kernel 16,539,724 bytes, generic ramdisk 2,546,610 bytes, empty cmdline;
`vendor_boot.img` header v4, vendor ramdisk 32,913,355 bytes at
`ramdisk_addr 0x66f00000`, `dtb_addr 0x47c80000`, cmdline
`bootopt=64S3,32N2,64N2`, and a `dt_table` with one 195,699-byte FDT that is
byte-identical to `stock/lk_main_dtb.dtb`. The decompressed `Image` has
`text_offset = 0` and `image_size = 0x24a0000`, so `entry` at
`KERNEL_PA 0x40000000` is right.

**Candidate:** `rock-kaiho-ufs-initramfs-slot-b-test.bin` (SHA-256
`f41a5b1a9435b093796b31c3674e1401d7f4b7949188a052f84eee76b1411ee2`), built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_BOOT_SLOT=1
KAIHO_UFS_STOCK_INIT=1 KAIHO_UFS_STOCK_PRELINK=1
KAIHO_UFS_VENDOR_PRELINK=0 KAIHO_UFS_RESET_DEVICE_ON_RETRY=1
KAIHO_UFS_HOST_RESET_ON_LINK_RETRY=0 KAIHO_UFS_HOST_RESET_ON_HBA_ENABLE=0
KAIHO_UFS_MTK_DEBUG_PROBE=1 KAIHO_UFS_MTK_XOUFS_CLK_CG=0
KAIHO_UFS_PRE_HBA_PEER_PROBE=0 KAIHO_UFS_INIT_ONLY=0 DEBUG=1`.
`platform/mediatek/mt6789/mt_linux.c` now reads both ramdisks into
`0x66f00000` (boot.img ramdisk first, vendor ramdisk appended page-aligned),
patches `/chosen` with `bootargs`, `linux,initrd-start/end`, the slot suffix
and `androidboot.force_normal_boot=1`, flushes the initrd, and reports
`L initrd <n>M ok` and `L dtb args ok` on screen. Not yet tested on device.

Still open even if the initrd is accepted: `/memory` in the shipped FDT
declares only 1 GiB and stock LK rewrites it with the real DRAM banks and the
secure-world reservations, and `atag,videolfb-*` still carries LK's garbage
`fb_base`, so the kernel has no working framebuffer console.

## Latest device evidence

The latest tested init-only WRAP was
`rock-kaiho-ufs-stock-no-xoufs-pre-hba-peer-probe-no-stage-debug-init-only-test.bin`
(SHA-256
`8b763d5400049af493466a5dadba8d12b5d0a3ca29a7715b84b19fdacfed3b8b`). Its
pre-HBA snapshot reported `HCS=0x10f`, `HCE=1`, `IS=0`, `m=0`,
`rc=8/8/8`, and values `ffffffff/ffffffff/ffffffff`. Linux UFSHCI defines
UIC result `0x08` as `UIC_CMD_RESULT_PEER_COMM_FAILURE`
([header](https://github.com/torvalds/linux/blob/master/include/ufs/ufshci.h)).
These were completed DME peer reads rejected for peer communication failure,
not invalid-attribute results; `m=0` is expected and `ffffffff` values are the
driver's untouched sentinels.

The probe runs before this attempt's HBA/reset and LINKSTARTUP. It establishes
that peer communication failed at that snapshot, despite HCS reporting
DEVICE_PRESENT/UIC-ready and the MTK probe's decoded link-up state. Since no
LINKSTARTUP had yet been issued in this init sequence, the reads are not
informative: source shows a peer DME read cannot succeed while the link is
down (see "Peer-DME reads" below). The only link evidence is the LINKSTARTUP
result and the UIC error registers. The MTK probe value changed from `0x21100001`
to `0x21100081`; only an undecoded bit differs. Do not infer meaning from
that bit. After cold init, LINKSTARTUP still fails with `HCS=0x8`, `IS=0x4`,
and `UECPA=0x80000010`; no UTP or Linux handoff occurred.

The same test still failed at UIC command `0x16` (`DME_LINKSTARTUP`), without
completion, with `HCS=0x8`, `IS=0x4`, and `UECPA=0x80000010`. The stock-default
DME setup completed without reported errors (`pre=s1 v0 f=0 rc=0`). The MTK
probe showed:

```text
before init:        0x21100081  -> VS_LINK_UP,   VS_HCE_BASE
after HBA enable:  0x15500081  -> VS_LINK_DOWN, VS_HCE_BASE
after LINKSTARTUP: 0x15500081  -> VS_LINK_DOWN, VS_HCE_BASE
```

The link was already DOWN at the post-HBA checkpoint. Relative to the prior
candidate with the XOUFS bit-7 write enabled, only probe bit 7 changed
(`0x15500001` to `0x15500081`); its meaning remains undecoded. Calibration and
orientation color diagnostics default off through `KAIHO_FB_CALIB=0`.
`KAIHO_FB_STAGE_DEBUG=0` now independently disables colored stage bands while
`KAIHO_FB_MARKER=1` retains the framebuffer mapping and text diagnostics.

Other tested platform state is already good:

- MTK UFS/AES clocks and the UniPro tick gate are enabled.
- REFCLK request/acknowledge reads `3`.
- VEMC is enabled and its power-good/QI status is set.
- Repeated host-reset, device-reset, timing, pre-link, and retry variations
  have not recovered `DME_LINKSTARTUP`.

These are measured constraints, not proof that the peer was usable before the
cold-init sequence.

## Peer-DME reads cannot succeed before LINKSTARTUP

Handoff step 2 is answered from source: **no**, a pre-link `DME_PEER_GET` is
not expected to work.

- `include/ufs/ufshci.h` defines `UIC_CMD_RESULT_PEER_COMM_FAILURE = 0x08` as
  the result when the host cannot reach the peer's DME. `DME_PEER_GET`
  (opcode `0x03`) is addressed to the remote DME and travels over the
  established UniPro link, so while the link is down `8` is the only possible
  outcome.
- `drivers/ufs/core/ufshcd.c` orders initialization the same way:
  `ufshcd_link_startup()` runs first and any failure aborts the probe; the
  link is marked "UniPro link is active now" only after it succeeds, and only
  then do `ufshcd_verify_dev_init()` and device-parameter reads run.

Therefore `pre=8/8/8` and the earlier `peer rc=8/8/8` results are the expected
reply from a down link. They are neither evidence that the device is dead nor
that it is healthy, and the earlier reading of them as independent proof of
unreachability is withdrawn. `ufs_peer_probe()` remains valid only where it is
already used, after a successful LINKSTARTUP.

Re-reading the failure signature against the same header: `UECPA=0x80000010`
is `UIC_PHY_ADAPTER_LAYER_ERROR` (bit 31) with code `0x10`,
`UIC_PHY_ADAPTER_LAYER_GENERIC_ERROR`, a generic PA-layer error rather than a
decoded handshake state. With `UECDL/UECN/UECT/UECDME=0` and no
`UIC_COMMAND_COMPL`, the host PA never finished the command; `HCS=0x8` (UCRDY
clear) agrees the controller is still holding it. The record says "the PA
command failed generically and never completed"; it does not locate the
handshake stage.

If a further device test is run, it should observe the handshake rather than
the peer: sample `IS`/`HCS` immediately after writing `REG_UIC_COMMAND` for
LINKSTARTUP and record whether `IS.UIC_LINK_STARTUP` (`0x100`) or
`IS.UIC_POWER_MODE` (`0x10`) asserts before `UIC_ERROR` (`0x4`). Presence of
`UIC_LINK_STARTUP` separates "PA started and the device never answered" from
"PA never started".

## Boot slot selection (2026-12-03)

The boot flow used fixed `boot_a`/`vendor_boot_a` offsets, so a device whose
ROM lives in slot b would have booted slot a. `KAIHO_BOOT_SLOT` (`0` = a,
`1` = b) now selects the slot, and if the preferred slot has no `ANDROID!`
header the other slot is tried. Offsets from `MT6789_Android_scatter.xml`:
`boot_a 0x2da00000`, `vendor_boot_a 0x31a00000`, `boot_b 0x54200000`,
`vendor_boot_b 0x58200000`. The screen shows `L boot_a parsed`/`L boot_b
parsed` and `L trying slot a|b` on fallback. Commit `8234eae8`.

**Candidate:** `rock-kaiho-ufs-slot-b-linkstart-full-test.bin` (slot b, full
init), LK payload 132,056 bytes (SHA-256
`04ea6c1babce3e5fb4b2f0f0e3b2f3883ca72feab6b87884e117f2714d0eb9c2`), signed
WRAP (SHA-256
`244974149353fb8d47386ad4dd1d4edb65071ad1743ac2a2008fedfe7595148f`).

## Device result: slot b read bad, booted stale slot a (2026-12-03)

On device the slot-b candidate printed `L boot_a parsed`, `L reading kernel...`,
then `L trying slot a`, and after a pause booted with `L kernel ready ok`,
`L inflating ok`, `L entry ready`, `L DTB ready -> booting`, then bootlooped.
Reading: the build-time preference was b, but the slot-b header did not validate,
so the fallback picked slot a — a stale ROM image — and handing that kernel off
loops. Two guesses were wrong: the slot came from a build-time define, and the
partition offsets came from the scatter template.

Fix (this commit):
- The active slot is read from the Android BCB in `misc` (`bootloader_control`
  at misc+2048, magic `0x42414342`, suffix `_a`/`_b`). A valid BCB is
  authoritative: if its slot has no usable image the flow stops with
  `L slot: misc image unusable` instead of booting the other slot.
  `KAIHO_BOOT_SLOT` and the cross-slot fallback only apply when misc has no
  valid BCB.
- Partition offsets are resolved from the on-device GPT (`boot_a`, `boot_b`,
  `vendor_boot_a/b`, `misc`), falling back per partition to the scatter values;
  the screen shows `L gpt partial` / `L no gpt, scatter offs`.
- The whole decision is on screen: row 1 `L hdr a=<OK|eN|xxxxxxxx> b=<...>`
  (valid `ANDROID!`, read error, or the first four bytes actually found), row 0
  `L slot: misc=a|b|? boot=a|b`, row 5 `L misc: e=<err> m=<magic>` when the BCB
  is rejected, and `L boot_a|b parsed` for the slot in use.

**Candidate:** `rock-kaiho-ufs-gpt-slot-test.bin` (full init, GPT + BCB slot
selection), LK payload 132,056 bytes, signed WRAP (SHA-256
`34df464563b5558da118b398925aedb5c12ed9e2c43202a1e73622e6295361d1`). No
device result yet.

## Device result: LINKSTARTUP actually completes (2026-12-03)

The user flashed `rock-kaiho-ufs-ls-handshake-trace-init-only-test.bin`
(SHA-256 `c7c0dbaaea82181167a5b6fabb1d641aefb2bfe036a21e02b1090dba93e7905c`)
and reported `init st=0 hcs=f hce=1`, `link=0`, `peer=7`, `smc=0/0 retry=0`
and the trace rows `L ls fs=4 h=8 t=1`, `L ls seen=404 e=4 t=1`,
`L ls c=18 rc=0`.

Reading: `DME_LINKSTARTUP` raised `UIC_ERROR` (~1 ms), then completed with
result `0` at ~18 ms (`seen=0x404` = `UIC_ERROR|UIC_COMMAND_COMPL`). The
immediate `-2` return on `UIC_ERROR` was aborting a command that was going to
succeed, and every earlier `link=-2` failure carries the same signature. Root
cause of the whole `DME_LINKSTARTUP` failure is the early error return, not
the device or the link.

Fix (commit `412a7250`): every `DME_LINKSTARTUP` now waits through
`UIC_ERROR` until the completion bit and takes its result from `UICARG2[7:0]`;
other UIC commands keep the old behaviour. This is the first change that
altered behaviour rather than only observing it.

**Candidate:**
`rock-kaiho-ufs-linkstart-completion-wait-full-test.bin`, same flags but
`KAIHO_UFS_INIT_ONLY=0`, so it runs the real init and proceeds to read
`boot_a`/`vendor_boot_a` and hand off to Linux. LK payload 136,152 bytes
(SHA-256 `41c35857050ca73c0e9ab31a1eecafc779e25b3bb77d8082ffb655890239ee1d`),
signed WRAP 2,792,544 bytes (SHA-256
`42317e23cf3b2d9f23252f0ca7e8920a7e3239a3882a58ae6ee3781e5dc48e28`), embedded
payload verified against `lk.bin`. No device result yet.

## Link-startup wait-window trace (candidate)

`uic_send()` now records what happens inside the `DME_LINKSTARTUP` wait
instead of only the terminal state. For the first LINKSTARTUP attempt it
samples every 100 µs and keeps: the first non-zero `IS` with `HCS` and time,
the OR of all `IS` samples, the first `UIC_ERROR` sample, and whether
`UIC_COMMAND_COMPL` ever arrived (with `UICARG2[7:0]`). A PA error no longer
ends that wait immediately; the poll runs to its normal 200 ms limit so a late
completion is visible. Other commands and all retry attempts keep the previous
behaviour (immediate `-2` on error).

On-screen rows (below the existing diagnostics):

```text
L ls f=<is> h=<hcs> t=<ms>     first non-zero IS, HCS there, time
L ls seen=<or> e=<is> t=<ms>   all IS bits seen, first error sample, time
L ls c=<ms> rc=<code> | c=none completion time and UIC result, or no completion
```

Reading it: `seen` without bit `0x100` (`UIC_LINK_STARTUP`) means the PA never
signalled link-startup progress before the error; `seen` with `0x100` means it
did progress and the failure is downstream. A non-zero `rc` with a completion
time means the command finished and the earlier immediate-error return was a
false negative.

**Candidate:** `rock-kaiho-ufs-ls-handshake-trace-init-only-test.bin`, built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_UFS_STOCK_INIT=1
KAIHO_UFS_STOCK_PRELINK=1 KAIHO_UFS_VENDOR_PRELINK=0
KAIHO_UFS_RESET_DEVICE_ON_RETRY=1 KAIHO_UFS_HOST_RESET_ON_LINK_RETRY=0
KAIHO_UFS_HOST_RESET_ON_HBA_ENABLE=0 KAIHO_UFS_MTK_DEBUG_PROBE=1
KAIHO_UFS_MTK_XOUFS_CLK_CG=0 KAIHO_UFS_PRE_HBA_PEER_PROBE=0
KAIHO_UFS_INIT_ONLY=1 DEBUG=1`. LK payload 123,864 bytes (SHA-256
`8a0b4694323e0c5d221134957ae288f66d37d3b5e2f340edee375d3f92d9d4d9`), signed
WRAP 2,792,544 bytes (SHA-256
`c7c0dbaaea82181167a5b6fabb1d641aefb2bfe036a21e02b1090dba93e7905c`). The
packager verified the stock hashes and expected patches, the embedded payload
matches `lk.bin`, and the partition padding is `0xff`. No device result yet.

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

## Pre-HBA peer probe result (tested)

`rock-kaiho-ufs-stock-no-xoufs-pre-hba-peer-probe-init-only-test.bin` is an
init-only diagnostic candidate (SHA-256
`d3f783e17c52e5b8e82806b64f55a36a51f6a17d437a9510ff38a10aacf30e52`, 2,792,544
bytes). User-tested result: `HCS=0x10f`, `HCE=1`, `IS=0`, `m=0`, followed by
the unchanged LINKSTARTUP failure. Thus all three peer reads failed, but the
individual return codes and values were hidden by the framebuffer color
overlay. This is a useful split: the HCS device-present indication is not
proof that the peer responds to DME commands.

## No-calibration retest (tested)

`rock-kaiho-ufs-stock-no-xoufs-pre-hba-peer-probe-no-calib-init-only-test.bin`
was tested with `KAIHO_FB_CALIB=0` (signed WRAP SHA-256:
`0c4f21cdcda44b5ac865a75b011f09b91d3b2717f6247066fc46bb7fedcf0cdd`). It
still reported `m=0` and the same LINKSTARTUP failure, while stage-color
bands obscured the per-attribute rows. This identified `KAIHO_FB_MARKER` as
covering both framebuffer text support and stage diagnostics; simply
disabling it would also remove the on-screen text.

## No-stage-debug diagnostic (tested)

`rock-kaiho-ufs-stock-no-xoufs-pre-hba-peer-probe-no-stage-debug-init-only-test.bin`
keeps `KAIHO_FB_MARKER=1` for on-screen text, but sets the new
`KAIHO_FB_STAGE_DEBUG=0` and `KAIHO_FB_CALIB=0`. Signed WRAP SHA-256:
`8b763d5400049af493466a5dadba8d12b5d0a3ca29a7715b84b19fdacfed3b8b`.
The 123,864-byte LK payload SHA-256 is
`0422ad271421e5a9f5080d5953ba3a2fc339e0a43ab1b600430d25004a3273d8`.
User-tested result: `L pre-peer h=10f/1 is=0 m=0`,
`L pre-peer rc=8/8/8`, and
`L peer val=ffffffff/ffffffff/ffffffff`. Disabling the stage bands exposed the
specific result: each read returns PEER_COMM_FAILURE before the attempt's
LINKSTARTUP. The image is still diagnostic only; it does not reach UTP or OS
handoff.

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

- [x] Capture pre-HBA HCS/HCE and issue guarded, read-only peer DME reads. The
  HCS device-present bit was set, but all three peer reads failed (`m=0`).
- [x] Read the pre-HBA peer probe's individual return codes and values:
  all three return UIC result 8 (`PEER_COMM_FAILURE`) before HBA/reset.
- [x] Compare the inherited pre-HBA state and stock BL2/LK `DME_LINKSTARTUP`
  path; determine what the available source says about peer-DME reads before
  startup. Answer: they cannot succeed while the link is down, so the
  `rc=8/8/8` snapshots are not evidence either way.
- [ ] Observe the link-startup handshake itself with the built
  `rock-kaiho-ufs-ls-handshake-trace-init-only-test.bin` (rows `L ls ...`):
  whether `UIC_LINK_STARTUP` (`0x100`) is ever seen, and whether the command
  completes late. Do not repeat the failed UIC reset ladder, generic
  host-reset, clock, rail, or retry variants without a source-backed
  distinction.
- [ ] Verify device-side peer DME reads after link startup.
- [ ] Verify zero-data UTP command and `boot_a` reads; diagnose descriptor or
  transfer issues only after the peer is reachable.
- [ ] Validate the existing kernel/DTB staging and ATF handoff on-device.
- [ ] Boot the intended Linux userspace and document recovery/rollback.

## Current development environment

The working copy is being used from WSL2/Linux at
`/home/stark/rock-lk-oss/kaiho`; this is not a native Windows build. Run Git
operations as Unix user `stark` for the configured GitHub authentication.
Some generated build files and the signed candidates were root-owned; they are
now owned by `stark` (one-time `chown -R`), so the normal build runs without
root:

```sh
PATH=$PWD/arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf/bin:$PATH \
  make mt6789-rock_kaiho TOOLCHAIN_PREFIX=aarch64-none-elf- -j8
```

Do not change Git's global safe-directory configuration.

Existing tools are already installed and should be reused:

- Ghidra 12.2: `/mnt/c/ghidra_12.2_PUBLIC`
- Temurin JDK 25: `/home/stark/.local/share/rock-kaiho-re-tools/temurin-25`
- Ghidra project: `/home/stark/kaiho-ufs-ghidra`
- Persistent trace script:
  `/home/stark/.local/share/rock-kaiho-re-tools/scripts/KaihoStockUfsTrace.java`
- Arm GNU Toolchain 14.2:
  `arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf/bin`
- WRAP packaging inputs/script: root `lk.img` and
  `/home/stark/rock-lk-oss/scripts/build-kaiho-fenrir.py`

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

## SIP probe result: no ATF service at all (2026-12-03)

Tested `rock-kaiho-ufs-sip-probe-test.bin`
(`442f46d9246410fd9141554ecc2d1cf7c3b02e4bb4bad85ce21b786d1a48f39d`).
The screen showed

```
smc ver=ffffffff
smc cnt=ffffffff
```

`SIP_SVC_VERSION` (0x8200ff03) is answered with `SMC_UNK` as well, so this ATF
registers no SIP service at all — it is not "only the kernel-boot id is
wrong". No SMC id can enter the kernel on this device.

## Direct kernel entry from LK (candidate `rock-kaiho-ufs-direct-entry-test.bin`)

`kaiho_boot_linux()` now probes five ids (PSCI_VERSION 0x84000000, the two SIP
service ids, then 0xC2000115 and 0xC2000200 — one screen row each, row 10..14)
and then enters the kernel itself instead of waiting for a handoff:

- `mt_boot.c`: copies `kaiho_entry_trampoline` to `KAIHO_TRAMPOLINE_PA`
  (0x48000000, free DRAM above the DTB and below the 0x48080000 console),
  patches in the kernel entry and DTB physical addresses, cleans the page,
  sets `VBAR_EL1` to that *physical* address and clears `SCTLR_EL1` M/C/I.
  The next fetch is unmapped, faults, and the exception lands in the trampoline
  with translation off.
- `mt_boot_entry.S`: 2 KiB all-slots vector page, PC-relative, which loads
  entry/dtb and `br`s to the kernel with x0 = DTB, x1..x3 = 0 (arm64 boot
  protocol). Same fault-on-MMU-switch mechanism as `arch/arm64/start.S`
  `arm64_enable_mmu`/`trampoline_vbar`, mirrored in the other direction.
- Flush range fixed to start at `KAIHO_KERNEL_PA` (0x40000000, 96 MiB), not at
  `entry_pa`: the Image header and the first 512 KiB of text sit below the
  entry and were never cleaned before.

Screen row 15 reads `L direct entry -> kernel`. If the board resets instead,
`L prv cp=6 arg=...` still records the pre-handoff breadcrumb.

## UFS link check + recovery (2026-12-03)

The `direct-entry-test` boot failed before any partition read: `L misc: e=-13`
and `L no gpt, scatter offs` mean every `READ(10)` timed out. With
`KAIHO_UFS_STOCK_INIT=0` the init only programs the lists and returns, and one
timeout left `UTRDLDBR` set with the list still running, so every later
command failed the same way.

- `mt_ufs.c`: a timeout (or UIC error) now records `UTRDLDBR`/`HCS` in
  `g_last_dbr`, clears `IS` and halts the request list before returning.
- `mt_ufs_recover()`: stop lists -> `HCE` off/on -> `LINKSTARTUP` -> reprogram
  the UTRL/UTMRL/PRDT -> peer probe. `mt_ufs_read()` retries the failing chunk
  once after one rebuild.
- `mt_linux.c`: after `mt_ufs_init()` it issues `TEST UNIT READY` to LU2 and
  shows `L link chk ocs=.. is=.. dbr=..`, then `L link rec rc=.. ocs=..`; boot
  aborts with `ERR_NOT_READY` if the device still does not answer, instead of
  falling back to scatter offsets.

Candidate `rock-kaiho-ufs-linkcheck-coldinit-test.bin` (2,792,544 B, SHA-256
`268a0758f1ee02434e3e6e6bf5a9efa6107511364fd09d025c0c6011cb0a19e2`) built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_UFS_STOCK_INIT=1 DEBUG=1`.

Note: `build-mt6789-rock_kaiho/config.h` had been left on the chainload config
(`KAIHO_BOOT_CHAINLOAD=1`, `KAIHO_BOOT_LINUX=0`); always pass the WRAP flags on
the command line.



- [POCO M5 device tree](https://github.com/picasso09/device_xiaomi_rock)
- [Xiaomi kernel source, `rock-u-oss`](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/rock-u-oss)
- [MTK G99 U-Boot reference](https://github.com/mnnoee/u-boot-mtk-g99)
- [Little Kernel upstream](https://github.com/littlekernel/lk)

## 2026-12-04 run: pstore-ramoops result and direct-entry candidate

`rock-kaiho-ufs-pstore-ramoops-test.bin` on device: full boot flow completes,
`L ramoops node ok`, cmdline seen, but `L prv jump 0` and
`L prv pstore: no buffer`. The DRAM marker written just before the SMC did not
survive the reset, so the pstore/ramoops post-mortem channel is dead on this
device (preloader DRAM re-init or kernel overwrite of the region; the previous
boot's kernel log cannot be recovered this way).

Conclusion: ATF's `0xC2000115` call is still the least-trusted link (every SIP
probe returned SMC_UNK and 0115 never returns). New switch
`KAIHO_BOOT_DIRECT` (target `mt6789-rock_kaiho/rules.mk`, default 0): with
`KAIHO_BOOT_DIRECT=1`, `kaiho_boot_linux()` skips all SMCs, writes the jump
marker, sets breadcrumb `BC_CP_DIRECT (8)` and enters the kernel from the
trampoline directly (EL1, MMU off, x0 = DTB).

Candidate `rock-kaiho-ufs-direct-noatf-test.bin` (2,792,544 B, SHA-256
`e03b0b4611fc5ac5a642271c111fc2b8181840d3f50064bb119d7bba31bed8db`) built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_BOOT_SLOT=1
KAIHO_BOOT_DIRECT=1 KAIHO_UFS_STOCK_INIT=1 DEBUG=1`. Payload verified to
contain the direct-entry code (no `kaiho_boot_linux_smc` call in the linked
`kaiho_boot_linux`).

## 2026-12-04 run: direct entry hangs — missing cache flush in direct mode

`rock-kaiho-ufs-direct-noatf-test.bin` on device: full flow, `L direct entry
-> kernel`, then the device **hangs** instead of resetting. Sample still reads
`L prv jump 0` / `L prv pstore: no buffer`, so DRAM really does not survive a
reboot here — the ramoops channel is dead on this SoC, twice confirmed.

Root cause found in code: `kaiho_boot_linux_smc()` cleaned the inflated Image
and the DTB out of LK's D-cache, but `KAIHO_BOOT_DIRECT=1` skips that function
entirely, so the kernel was entered with caches off while those regions were
still dirty in LK's cache — the kernel read stale DRAM (garbage Image / FDT)
and wedged silently.

Fix: `platform/mediatek/mt6789/mt_linux.c` now flushes kernel (`klen`), initrd
(`rd_len`) and the DTB (`DTB_BUF_MAX`) immediately before `kaiho_boot_linux()`
for every path, plus `dsb sy`.

Candidate `rock-kaiho-ufs-direct-flush-test.bin` (2,792,544 B, SHA-256
`7d5f1d1b49b9260c5418ad2c7dfb0e4c87ec3a1f4722c1b7d605022f15664a12`), built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_BOOT_SLOT=1
KAIHO_BOOT_DIRECT=1 KAIHO_UFS_STOCK_INIT=1 DEBUG=1`. Verified in `lk.elf.lst`
that the flow emits three `arch_clean_invalidate_cache_range` calls
(0x40000000+klen, 0x66f00000+rd_len, 0x47c80000+0x40000) before the jump.

## 2026-12-04 run: direct entry still hangs — visible trampoline markers

`rock-kaiho-ufs-direct-flush-test.bin` on device: same silent hang after
`L direct entry -> kernel`. Cache flushing was not the whole cause.

Suspected cause (code, mt_boot.c): the handoff masked async aborts
(`msr daifset, #0xf`) immediately before clearing SCTLR_EL1.M. The fetch that
follows the MMU-off transition is then an SError, and a masked SError is never
delivered: the core retries the aborted fetch forever with no vector taken.

Changes:
- `mt_boot.c`: `daifset #0xd` + `daifclr #0x4` so PSTATE.A is clear and the
  abort is delivered to VBAR_EL1.
- `mt_boot_entry.S`: the trampoline now paints a 60-row band at y=1400 in both
  scanout buffers, uncached, before branching: green = CPU reached the handoff,
  red = the kernel was entered and faulted straight back into our vector, no
  band = the abort was never delivered (LK wedged at the SCTLR write).
- `mt_linux.c`: row 17 prints DT facts (`dtb mem=Y cpu=Y ovl=n 85K`) — a dtbo
  overlay passed as the base DT would panic the kernel with no console.

Candidate `rock-kaiho-ufs-tramp-marker-test.bin` (2,792,544 B, SHA-256
`e3e38ab20aeb3630a226da6cc2ddc1bdbb1fc0355f18c330e28456d081257cf4`), built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_BOOT_SLOT=1
KAIHO_BOOT_DIRECT=1 KAIHO_UFS_STOCK_INIT=1 DEBUG=1`.

## 2026-12-04 run: the kernel got a base DT — the stock flow merges `dtbo`

`rock-kaiho-ufs-tramp-marker-test.bin` on device: green band and a silent hang,
no red band. The band is painted before `br x1`, and no red means the kernel
never faulted back into the trampoline's vectors, so it executed at least to
`__primary_switched` (which installs Linux's own VBAR_EL1) and into
`start_kernel` with its own MMU on. The failure is kernel-side and silent.

Root cause found in the stock LK log (`expdb.log`, strings dump of the expdb
partition): the stock flow loads the `dtbo` partition (68067 bytes) and merges
it over LK's `lk_main_dtb` — `after overlay, fdt size(263702)` — before it
inits display, GPIO, I2C and charger. The base DT (195699 bytes, `stock/
lk_main_dtb.dtb`, has `__symbols__`) is only the platform template; the overlay
adds the panel, PMIC and board GPIO nodes. Our flow handed the kernel the base
DT only (`dtsz=0` in the stock `vendor_boot` v4 header, so nothing better was
available): no panel node, no `console=tty0`, and early probe stops with no
console — the observed silent hang.

Also from the stock log: LK passes the detected panel name to the kernel
(`lcm_name = dsi_panel_l19a_36_02_0a_dsc_vdo_lcm_drv`) and the framebuffer it
is already scanning out.

Changes (`mt_linux.c`):
- `dtbo_apply()`: reads `dtbo_b` (0x5da00000) / `dtbo_a` (0x35a00000, GPT
  lookup first), finds the DTBO magic (searched, the file is mkimg-wrapped),
  validates the header/entry table, and applies entries with
  `fdt_overlay_apply` until one takes. Staging buffer is the kernel's, free
  after inflate.
- `DTB_BUF_MAX` 0x40000 -> 0x100000: the merged tree is 263702 bytes on this
  board, so 256 KiB was not even enough to hold it.
- `atag,videolfb-lcmname` filled with the stock panel name (overridable via
  `KAIHO_LCM_NAME`).
- Row 17 now reports the merge: `L dtb mem=Y cpu=Y dtbo=<entry> <KiB>`.

Candidate `rock-kaiho-ufs-dtbo-merge-test.bin` (2,792,544 B, SHA-256
`1b654e9f8bb3dae6e4edf26f3912c3f459c24ecabbff599c3a387e7cd53f2f2d`), built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_BOOT_SLOT=1
KAIHO_BOOT_DIRECT=1 KAIHO_UFS_STOCK_INIT=1 DEBUG=1`; full clean build exits 0
(only the pre-existing `-Wint-to-pointer-cast`/prototype warnings), and the
packaged image contains the `dtbo_a`/`dtbo_apply` strings and the panel name.

What to expect: `L dtb ... dtbo=0 257K` (merge took) instead of `ovl=n 191K`.
If the overlay is what the kernel was missing, the panel should come up under
fbcon and show the kernel's own log. If the merge fails, the row prints the
`dtbo_apply` return code: -1 read, -2 no magic, -3 bad header, -4 size,
-5 read, -6 no entry applied.

## Run: dtbo=3/16777216 — the container is big-endian

Test of `rock-kaiho-ufs-dtbo-merge-test.bin` gave `L dtb mem=Y cpu=Y
dtbo=-3/16777216 191K`. The `-3` is the bad-header code, and the printed
`entry_count` of 16777216 (0x01000000) is the give-away: Android's DTBO
container (mkdtimg) stores the header and entry fields big-endian, while
`dtbo_apply()` read them with the little-endian `rd32()`. A real
`entry_count = 1` therefore read as 0x01000000, `total_size = 68067` as
0xe3090100, and the size sanity check rejected it — so nothing was applied and
the tree stayed at the bare 191 KiB base.

- `mt_linux.c`: added `rd32be()`; magic search, `total/hsize/esz/count/eoff`
  and each entry's `dt_size/dt_offset/id/rev` now use it. The FDT the entry
  points at is still little-endian and untouched.
- Reproduced the failure on the host with the device's own `dt/dt.0` wrapped in
  a correct mkdtimg container: the old parse gives `total=0xe3090100
  hsize=0x20000000 count=16777216 eoff=0x40000000 -> -3` (identical to the
  screen row); the new parse gives `total=68067 hsize=32 esz=32 count=1
  eoff=32 -> ok`, and `fdtoverlay base + dt.0` merges cleanly to 250610 bytes
  carrying `atag,videolfb-islcmfound`/`lcmname`.

Candidate `rock-kaiho-ufs-dtbo-be-test.bin` (2,792,544 B, SHA-256
`7bb29409def1942d80ca4b88c7963d321febe23e5d5a1cebeb8d2af98f3f9cef`), same
build flags as the previous image. Expect `L dtb ... dtbo=0 245K`; a negative
number still means the code above.

## Run: dtbo=-2/0 — magic constant and FDT alignment

After the big-endian fix the row became `dtbo=-2/0 191K`: no magic found. Two
mistakes behind it:

1. `DTBO_MAGIC` still held the little-endian number `0x1eabb7d7`. Read with
   `rd32be()` the on-disk bytes `d7 b7 ab 1e` are `0xd7b7ab1e`, so the scan
   could never match. Constant corrected (GCC folds the compare back into
   `cmp w, #0x1eabb7d7`, so the object shows the old number — that is the
   optimised form, not stale code). The scan also steps one byte at a time now
   so an unaligned mkimg header cannot hide the container.
2. `fdt_check_header()` in `external/lib/fdt/fdt.c` rejects any FDT that is not
   8-byte aligned. The container sits at `at` bytes into the partition, so the
   entry's FDT pointer could be unaligned and every entry was skipped
   (`-6`, "nothing applied"). The partition is now read into the staging buffer
   shifted by `(8 - at%8)%8` so the container lands 8-byte aligned.

Verified by compiling the real `dtbo_apply()` body natively against libfdt and
feeding it a mkdtimg container built from the device's `dt/dt.0`: with the old
code the container at an unaligned offset gives `rc=-6` (the screen's value);
with the fix, wrappers of 0, 4, 8 and 513 bytes all give `rc=0` and a merged
tree of 250610 bytes carrying `atag,videolfb-islcmfound`/`lcmname`.

Candidate `rock-kaiho-ufs-dtbo-align-test.bin` (2,792,544 B, SHA-256
`e41ea69cd61ec2b1eb078716123adeee5fb4619b82a580b3dac8f0a0a734a26b`). Expect
`L dtb mem=Y cpu=Y dtbo=0 244K` (`fdt_pack` runs before the row, so the K is the
real merged size).

## Run: dtbo=0 245K — the overlay merges; the kernel is now the blind spot

`rock-kaiho-ufs-dtbo-align-test.bin` produced `L dtb mem=Y cpu=Y dtbo=0 245K`,
so the DTBO container, the entry and the merge all work. The screen still only
shows LK's green stage band, which is drawn by LK, not the kernel: with no
console the kernel's fate is invisible. (The trampoline's own band is a second
green, so its presence does not prove the kernel ran either.)

Next image gives the kernel a console: a `simple-framebuffer` node is added to
the merged tree pointing at the buffer LK is already scanning out, plus
`fbcon=nodefer`, so simplefb/simpledrm can bind at subsys_initcall and fbcon
print the kernel log on the panel long before MTK DRM would.

- `mt_linux.c`: builds `/framebuffer@fe06c000` (`compatible =
  "simple-framebuffer"`, `reg = <0 0xfe06c000 0 0x9f6000>`, 1080x2400,
  stride 4352, `a8r8g8b8`); the FDT cell values go through `cpu_to_fdt32()`,
  otherwise the kernel would read the base byte-swapped. Appends
  `fbcon=nodefer` and rewrites `chosen/bootargs`. New row 19: `L fb node ok`.

The node construction was checked on the host against libfdt with the real
merged tree: `rc=0`, and `dtc` decodes `reg = <0x00 0xfe06c000 0x00 0x9f6000>`,
`stride = <0x1100>`, `width = <0x438>`, `height = <0x960>`. The first attempt
wrote the cells little-endian and decoded as `0xc006fe...`; that caught the bug.

Candidate `rock-kaiho-ufs-fbconsole-test.bin` (2,792,544 B, SHA-256
`facf082a65db8c64148c24993021fe81e44ec2b364561384efd7529a9ca3618b`). If the kernel
runs at all, its log should appear on the panel; a still-blank screen after the
handoff then means it faults before simplefb binds.

## Run: fbconsole=FAIL — this kernel has no console at all, and the FDT had a bug

On device: `L dtb args FAIL`, `dtbo=0 1024K`, `L fb node ok`, then the green band
and nothing. Two separate faults, both in code added by the previous image.

1. `fdt_add_subnode(fdt, 0, "framebuffer@fe06c000")` inserts near the start of
   the structure block and shifts everything after it, so the `choff` cached
   before the call is stale: the final `fdt_setprop_string(choff, "bootargs")`
   returned `FDT_ERR_BADOFFSET` (-4), which skipped `fdt_pack` — hence the 1 MiB
   (unpacked) tree instead of 245K. Reproduced on the host against the real
   merged tree. Root offsets must never be cached across a structural write.
2. The console route cannot work in this kernel at all. `strings` on the exact
   Image we boot (boot.img's kernel, verified: 16,538,700 B, same as the
   partition payload) has zero hits for `simple-framebuffer`, `simpledrm`,
   `fbcon`, `register_framebuffer` and `switching to colour frame buffer`. It
   is a pure DRM kernel with no fbdev and no VT, so a framebuffer node and
   `fbcon=nodefer` can never produce output, and `console=tty0` has nothing to
   attach to. `ramoops`/`pstore` strings *are* present.

Changes (`mt_linux.c`): the framebuffer node, `fbcon=nodefer`, the extra
`console=tty0` and the `atag,videolfb-*` overrides are gone. LK paints the
panel but never runs the LCM init sequence, so the shipped template
(`islcm_inited = 0`) is the truthful state and MTK DRM does its own bring-up;
overriding it claimed a panel LK had not programmed, with a hardcoded
`KAIHO_LCM_NAME` while the DT lists two panel variants. The handoff now writes
only `/chosen` properties, and nothing adds a node afterwards.

Verified: firmware build exits 0 with no warnings for `mt_linux.c`; host replay
of the new order against libfdt with the real merged tree returns `rc=0` for the
ramoops node, bootargs, initrd props and `fdt_pack`, packs to 250,578 B and the
result passes `fdt_check_header`. Packaged payload is byte-identical to the
built `lk.bin`.

Candidate `rock-kaiho-ufs-clean-dtb-test.bin` (2,792,544 B, SHA-256
`08cb1c9a9a9b57d6668f4a47b717714d2a0fd2814d24709e949b888f3682efc7`). Expected rows:
`L dtb args ok`, `L dtbo=0 245K`-ish (`dtbo=0 250K` packed), no `fb` row.

Open: the kernel still dies before its first `device_initcall` (no ramoops
buffer appears), and with no VT, no fbdev and no reachable UART there is no way
to read a log from it. Remaining leads: `/memory` in the embedded DT says 1 GiB
while the preloader logs `orig_dram start 0x40000000 size 0x80000000`, and stock
LK patches several values into that DT before booting (memory size, videolfb,
`pcba_config`) that this LK does not.

## Initrd read throughput (2026-12-04)

The initrd phase (`L reading initrd...` to `L initrd 34M ok`) took ~68 s on
device while the 15.8 MB kernel read looked fast. Sizes from the boot images:
`boot.img` kernel 16,538,700 B, ramdisk 2,545,074 B; vendor ramdisk (vendor_boot)
33,534,084 B — so the phase is ~34.5 MB, dominated by the vendor ramdisk, and the
implied throughput is ~0.5 MB/s with the old 32-block (128 KiB) READ(10) chunk:
272 command round trips, ~250 ms each.

Change: `mt_ufs_read_blocks()` in `mt_ufs.c` takes an explicit chunk size;
`mt_ufs_read()` now defaults to `KAIHO_UFS_CHUNK_BLOCKS` = 256 blocks (1 MiB, 8
PRDT entries of 128 KiB), cutting the vendor ramdisk to 32 commands. Every read
records elapsed time and command count (`mt_ufs_last_read_us()`,
`mt_ufs_last_read_cmds()`), shown on the boot rows:

- row 5: `L kernel read ok <ms> n=<cmds>`
- row 4: `L initrd <M>M ok <ms> n=<cmds>`
- row 19: `L bnch 1M: 128K=<ms> 1M=<ms>` — same 1 MiB read twice, 32-block vs
  256-block chunks, run just before the handoff. This separates per-command
  overhead from real bandwidth in a single boot.

Candidate `rock-kaiho-ufs-readbench-test.bin` (2,792,544 B, SHA-256
`d9be9281a54ee2972bf512d65facac50f4741b7aca4fe86d1fdb1b81bdbb234b`), built with
`KAIHO_BOOT_CHAINLOAD=0`. Target: vendor ramdisk read under 10 s (from ~68 s).

Measured on device (`readbench` image, rows 4/5): initrd **58808 ms in 35
commands**, kernel **26899 ms in 16 commands**. That is ~0.59 MB/s in both
cases, i.e. `n` matches bytes / 1 MiB exactly (no retries) and the cost tracks
bytes, not commands — making the read path throughput-bound, not
round-trip-bound. Batching alone therefore cannot fix it. 0.59 MB/s (~4.7 Mbit/s)
is the signature of the UniPro link sitting in PWM (slow) mode: `ufs_change_pwr_mode()`
exists but has never been called, so nothing raises the link to HS-G3.

Probe image `rock-kaiho-ufs-pwrmode-test.bin` (2,792,544 B, SHA-256
`163cc1aa9f8a6d56fc87d6b92f6e7530e5a791c63a06940b081f908e358883ad`), built with
`KAIHO_BOOT_CHAINLOAD=0 KAIHO_BOOT_LINUX=1 KAIHO_BOOT_SLOT=1
KAIHO_BOOT_DIRECT=1 KAIHO_UFS_STOCK_INIT=1 DEBUG=1`. `mt_ufs_pwr_probe()`
(`mt_ufs.c`, called from `mt_linux.c` once the link is ready) times a 256 KiB
read, calls `ufs_change_pwr_mode()`, times it again, and rebuilds the controller
if the change made reads slower. Rows:

- row 12: `L pwrb p=<PA_PWRMODE> g=<tx/rx gear> q=<peer pwr> <KB/s>` before
- row 13: `L pwra ... <KB/s>` after (a `pwrr` row 12 appears only on fallback)

### Result: the link was in PWM slow mode (fixed)

On device the probe read `pwrb p=55 g=1/1 q=55` and `pwra p=11 g=3/3 q=11`, i.e.
PA_PWRMODE 0x55 is `(PWR_SLOW_MODE<<4)|(PWM_G1)` on both sides and the change put
both host and peer into `(PWR_FAST_MODE<<4)|(HS_G3)`. The phase timings are the
authoritative numbers:

| phase | PWM (before) | HS-G3 (after) | rate |
| --- | --- | --- | --- |
| initrd 34.5 MB, 35 cmds | 58808 ms | **40 ms** | ~860 MB/s |
| kernel 15.8 MB, 16 cmds | 26899 ms | **18 ms** | ~880 MB/s |

~1470x on the initrd phase, and the boot hang (`PM: calling irq_gc`) is gone — it
was the slow link, not a kernel bug. Budget from here on: initrd read **under
1 s** (currently 40 ms); anything above that is a regression.

`rock-kaiho-ufs-hsg3-handoff-test.bin` (2,792,544 B, SHA-256
`7c170220f8b7790572b64e6f12b10ffd2a87fc475bb24c716738d8981b4d6d6d`) adds
`mt_ufs_link_restore()`, called just before the handoff: it drops the link back to
PWM-G1 (`ufs_pwr_slow()`) and re-measures on row 14 `L pwrrst ...`, so the kernel
gets the link state its own ufs-mtk driver expects at probe instead of a live
HS-G3 link with LK's PA settings still applied. The 256 KiB probe row's KB/s figure
runs faster than the link's physical rate (timer resolution), so treat it as a
direction indicator; use the phase rows for real rates.

After this fix the kernel reaches userspace and panics inside
`__arm64_sys_init_module -> load_module` (varying offsets, sometimes `bad PC
value`), with KernelSU in the boot path. That is kernel side; LK can only change
the handoff state (above) or bootargs.


## Log block: full width, more lines, smaller cells

The kernel trace you read on the panel is **LK's ramoops readback block**
(`mt_pstore_show_prev()`), not the kernel painting its own console: the boot_a
Image has no `fbcon`, no `vt`/`tty0` and no `register_framebuffer` (checked in
the decompressed Image), so `console=tty0` never registers and the kernel has no
way to write to the LCD. The kernel's ring buffer reaches the screen only
because `pstore/ramoops` dumps it on panic and LK prints it on the next boot.

That block used to draw 88 columns at 24 px cells, i.e. only **44 of them fit
the 1088 px panel** — every trace line was cut mid-word, which is where the
mangled symbols in earlier reports came from.

Changes:
- `kaiho_text.c`: `kaiho_fb_text_px(y, scale, ...)` draws one line at an
  absolute pixel row with a caller-chosen cell size; the column limit is now
  `FB_ROW_PX / (8 * scale)` instead of a fixed 44. `kaiho_fb_text(row, ...)`
  keeps the 24 px status rows exactly as before.
- `mt_pstore.c`: the log block uses 16 px cells (`PSTORE_SCALE 2`) at the same
  y (1584) as before, so it stays below the damaged band, with **68 columns and
  30 rows** (y=1584..2064).
- `mt_pstore.c`: when zones exist but their bodies decode to nothing (record
  headers or compression this reader does not model), it now falls back to the
  raw-text scan instead of printing "empty" and stopping.

`rock-kaiho-ufs-logview-test.bin` (2,792,544 B, SHA-256
`929638811902ec77a7104216ef2e19181a21f6ffb780f623c01499901c26c99d`) is that
change. Next boot should show the panic's own first line
(`Kernel panic - not syncing: ...`), which has never fit on screen before.

## Log block: wrap instead of clip, anchor on the oops header

On device the wider block still cut the lines that matter. Two faults, both in
the reader:

- 68 columns is the whole 1088 px panel, and an arm64 oops line is 76-90 chars,
  so `Code:` and `Kernel panic - not syncing:` still lost their tails. The row
  loop now **wraps** a longer line onto the next row instead of dropping the
  rest of it (still 30 rows, so the window shows fewer whole log lines).
- The window opened at a fixed 30-line tail, and an arm64 register dump alone
  is longer than that, so the **oops header fell off the top**: the ESR line,
  `Unable to handle kernel paging request at virtual address ...` and `pc`/`lr`
  were never on screen. `oops_window_start()` now finds the first
  `Internal error:` in the buffer (record 0 first, so the newest record wins),
  rewinds to its line start, and then walks back up to 1600 chars for the
  nearest preceding `Unable to handle kernel` line — the abort description
  (address, ESR, EC, ISS) sits between the two. Logs with no oops keep the old
  tail behaviour.
- A log shorter than 30 lines used to draw **nothing at all** (the tail scan
  left `from == log_len`); it now starts at the top of the buffer.

The header row gained `, oops:` when the window is anchored on a dump, so it is
obvious the view is not the tail. Verified on the host against the real file
(stub headers, real ramoops window, the three zones from the device paste):
header, `pc`, `lr` and the faulting address all land inside the 30 rows, and a
zone with the paging-request line present anchors on that line.

`rock-kaiho-ufs-oopsview-test.bin` (2,792,544 B, SHA-256
`307a1c249fbba5e6421a0bbac79138fdc77ce11816888c67844b85e8e31c81c2`).

## Panic log to expdb: pull it instead of photographing it

The on-screen block can never be big enough to hold an arm64 oops, and the
panel itself has a damaged band. The whole captured log is now also written to
the **expdb** partition, which can be pulled off the device with mtkclient.

- `mt_ufs.c`: one builder (`ufs_data10()`) now issues READ(10) or WRITE(10);
  they differ only in the UTRD data direction, the UPIU R/W flag and the CDB
  opcode. `mt_ufs_write_blocks()` chunks a write the same way reads are
  chunked, and `mt_ufs_sync_cache()` sends SYNCHRONIZE CACHE(10) — without that
  flush the record can still sit in the device's write cache when the boot loop
  resets the SoC, so it would always be lost.
- `mt_pstore.c`: the capture buffer grew from 4 KiB to 192 KiB (a whole oops
  plus the console tail), the per-record inflate buffer now covers a full
  256 KiB ramoops record, and `mt_pstore_dump_expdb()` writes the record:
  32-byte header (`HLG1` magic, length, crc32, jump count, total size) in its
  own 4 KiB block, then the text, starting one block later.
- Placement: expdb is 128 MiB at byte offset 0x308000 on LU2; the record lands
  4 MiB before the end of the partition, away from the preloader's own expdb
  log, which grows from the front. The exact offset within the partition is on
  the `L expdb +<hex> n=<len> ok` status row (row 20, below the reads).
- The write is verified by reading the header block back, so a silent failure
  shows as `L expdb readback FAIL` instead of a dump that is not there.

Pulling it:

```
mtk r expdb expdb.bin
python3 - expdb.bin <<'PY'
import sys, zlib, struct
d = open(sys.argv[1], 'rb').read()
off = len(d) - 0x400000                      # 4 MiB before the end
magic, ln, crc, jumps, total = struct.unpack('<4sIIII', d[off:off+20])
assert magic == b'HLG1', magic
text = d[off+4096:off+4096+ln]
print('jumps', jumps, 'len', ln, 'crc ok', zlib.crc32(text) == crc)
print(text.decode('utf-8', 'replace'))
PY
```

`rock-kaiho-ufs-expdbdump-test.bin` (2,792,544 B, SHA-256
`f0a06bd1b431b33c7278e9c0b82190db17f62bbce40d693d05a168c8c41eb8a7`).
