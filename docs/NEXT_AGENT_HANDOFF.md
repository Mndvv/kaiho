# Copy/paste prompt for the next AI agent

```text
Continue the Kaiho UFS bring-up investigation and work toward a real fix; do
not stop at summarizing or repeat failed experiments. The user has little
Copilot usage left, so first read the existing evidence and document any
important finding before doing expensive work.

## Workspace and current revision

- This is WSL2/Linux, not native Windows.
- Kaiho repository: /home/stark/rock-lk-oss/kaiho
- Parent workspace (not a Git repository): /home/stark/rock-lk-oss
- The latest device-status update is commit c3cd80b8; this prompt is added in
  commit a0c4c78d. Start from current HEAD on branch `kaiho`, remote
  https://github.com/Mndvv/kaiho.
- Run Git operations as Unix user `stark` for configured GitHub auth. Build
  outputs and signed candidates used to be root-owned; they are now owned by
  `stark`, so build without root:
  `PATH=$PWD/arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf/bin:$PATH
  make mt6789-rock_kaiho TOOLCHAIN_PREFIX=aarch64-none-elf- -j8`. Do not change
  global Git safe-directory settings.
- First inspect Git status and preserve any uncommitted user changes.
- Read `README.md`, `docs/PROJECT_STATUS.md`, and
  `/home/stark/rock-lk-oss/HANDOVER_NOTES.md`, especially §§5.20s, 5.20t,
  5.20aa–5.20ba. The root handover notes are outside the Kaiho Git repo.

## Goal and verified status

The target is Xiaomi POCO M5 (`rock`/`stone`), MT6789 / Helio G99. Kaiho runs
as BL33 through early LK initialization, but UFS startup fails and Linux has
never booted. The current task is to find a source-backed explanation for
`DME_LINKSTARTUP` failure and implement/test a narrowly justified fix.

Latest tested init-only WRAP:
`/home/stark/rock-lk-oss/rock-kaiho-ufs-stock-no-xoufs-pre-hba-peer-probe-no-stage-debug-init-only-test.bin`
SHA-256:
`8b763d5400049af493466a5dadba8d12b5d0a3ca29a7715b84b19fdacfed3b8b`

User's latest output:

  L UFS init stage=2 err=-20
  L init st=2 hcs=8 hce=1
  L init is=0 pa=0 dl=0
  L init pre=s1 v0 f=0 rc=0 link=-2
  L init clk=6060303/0 ref=3
  L init vcc=1/c000 rc=0 peer=0
  L uic p=3 is=4 rc=ff
  L UIC cmd=16 arg1=0
  L UIC HCS=8
  L END PA=80000010 DL=0
  L END N=0 T=0 DME=0
  L UFS p=21100081>15500081>15500081
  L pre-peer h=10f/1 is=0 m=0
  L pre-peer rc=8/8/8
  L peer val=ffffffff/ffffffff/ffffffff

Interpretation, with the key caveat:

- The three completed pre-HBA `DME_PEER_GET`s returned UIC result `8`, which
  Linux UFSHCI names `UIC_CMD_RESULT_PEER_COMM_FAILURE` (not invalid attribute).
  `ffffffff` values are the driver's untouched sentinels; `m=0` is consistent.
- These peer reads ran before this attempt's HBA/reset and before its
  `DME_LINKSTARTUP`. They prove peer communication failed at that snapshot,
  despite HCS `0x10f` and the MTK probe's decoded link-up state. They do NOT
  show that peer reads should succeed before a fresh LINKSTARTUP, and source
  confirms they cannot: a peer DME read needs the link up, so result `8` is
  expected and is not evidence either way. See the "Peer-DME reads cannot
  succeed before LINKSTARTUP" section of `docs/PROJECT_STATUS.md`.
- After cold init, `DME_LINKSTARTUP` (UIC opcode `0x16`) still ends in UIC error
  (`IS=4`) without a completion result (`rc=ff`), with HCS `0x8` and generic
  UECPA `0x80000010`. This candidate stops before UTP; no storage or Linux
  handoff occurred.
- The probe changed from `0x21100001` to `0x21100081`; only bit 7 differs and
  its meaning is unknown. Do not infer a link improvement from it.
- §5.20s already saw peer result `8/8/8` after a failed UTP attempt. This
  pre-HBA result adds timing information; it is not a new successful path.

## What to investigate next

1. Trace the exact current call order in
   `platform/mediatek/mt6789/mt_ufs.c`: when the pre-HBA peer probe executes,
   which controller/link state is inherited, what has been written before it,
   and what differs before the later `DME_LINKSTARTUP`.
2. (Answered 2026-12-03, see `docs/PROJECT_STATUS.md`.) Pre-HBA peer DME reads
   are not expected to work: result `8` is the defined reply from a down link,
   and Linux issues peer reads only after a successful link startup. Compare
   the host/UniPro setup to stock LK/BL2 only for remaining discrepancies;
   do not re-derive the peer-read point.

3. Focus on the actual LINKSTARTUP prerequisites and the lower UniPro/M-PHY
   state rather than revisiting UTP descriptors: the latest init-only
   candidates fail at LINKSTARTUP. The initial MTK `VS_LINK_UP` field and HCS
   `DEVICE_PRESENT` are not, alone, proof of working peer communication. If a
   further flash is made, sample `IS`/`HCS` after writing `REG_UIC_COMMAND` and
   report whether `IS.UIC_LINK_STARTUP` (`0x100`) or `IS.UIC_POWER_MODE`
   (`0x10`) asserts before `UIC_ERROR` (`0x4`) — that separates "PA started and
   the device never answered" from "PA never started".
4. Propose another flash only when a specific code/source discrepancy predicts
   a measurable result. Prefer an init-only signed-WRAP diagnostic that
   separates one hypothesis and prints UIC completion/result plus relevant
   before/after state. Do not present a diagnostic image as a boot fix.

Do NOT repeat these without new evidence:
- XOUFS bit-7 enable/skip variants; skipping it did not fix LINKSTARTUP.
- Generic reset, host-reset, clock, REFCLK, rail, retry, or stock-default DME
  variants already described in the handover.
- The UIC RESET/POWERON/ENABLE/LINKSTARTUP ladder: DME_RESET destroyed the
  inherited state (§5.20t/u). Do not issue DME_RESET again by guesswork.
- Any already-tested binary unchanged.

## Files, tools, and safe build/flash boundaries

- Main investigation: `platform/mediatek/mt6789/mt_ufs.c`
- Target options: `target/mt6789-rock_kaiho/rules.mk`
- Framebuffer stage colors/calibration are off by default. Keep
  `KAIHO_FB_MARKER=1` for on-screen text; do not turn it off to hide colors.
- Existing Arm GNU Toolchain 14.2:
  `kaiho/arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf/bin`
- Existing Ghidra 12.2: `/mnt/c/ghidra_12.2_PUBLIC`
- Existing Temurin JDK 25:
  `/home/stark/.local/share/rock-kaiho-re-tools/temurin-25`
- Existing Ghidra project: `/home/stark/kaiho-ufs-ghidra`
- Persistent trace script:
  `/home/stark/.local/share/rock-kaiho-re-tools/scripts/KaihoStockUfsTrace.java`
- Stock combo: `/home/stark/rock-lk-oss/lk.img`
- WRAP packager: `/home/stark/rock-lk-oss/scripts/build-kaiho-fenrir.py`
- Useful source references:
  - https://github.com/picasso09/device_xiaomi_rock
  - https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/rock-u-oss
  - https://github.com/mnnoee/u-boot-mtk-g99
  - https://github.com/torvalds/linux/blob/master/include/ufs/ufshci.h

Never flash raw `lk.bin`, a combo container as flat code, or any preloader.
For this device, use only a verified signed WRAP built from the correct stock
combo and the established `lk_a` procedure; preserve recovery/stock backups.
Record candidate SHA-256 and packaging verification. Do not install/download
Ghidra or JDK again; they already exist.

The user asks that important work be documented and committed/pushed so a
usage interruption does not lose it. Keep `README.md`, `docs/PROJECT_STATUS.md`,
and the root handover notes current; use Unix user `stark` for Git. Include
the repository's required Copilot co-author trailer in any new commit.
```
