LOCAL_DIR := $(GET_LOCAL_DIR)

MODULE := $(LOCAL_DIR)

PLATFORM := mediatek
SUB_PLATFORM := mt6789

# Two link personalities. The default is the one that can be flashed; see the
# banner the build prints for which one it produced.
#  KAIHO_BOOT_CHAINLOAD=0 (default): linked for the stock lk partition base
#    0x50f00000, used by the advanced combo/WRAP path (fastboot flash lk,
#    ~2.79M). This is the only personality that runs when packed into the lk
#    partition. A chainload build packed there shows nothing at all -- no rows,
#    no kernel -- because LK is linked where nothing jumps to it. That was read
#    as "the image is dead" twice, so the flashable personality is now the
#    default and chainload has to be asked for.
#  KAIHO_BOOT_CHAINLOAD=1: pack as boot.img v4 kernel payload (fastboot flash
#    boot, not lk). stock MT6789 LK allocates the kernel window as mblock
#    "mb_kernel" at 0x40000000 size 0x7c80000 (see expdb: "mb_kernel start:
#    0x40000000"), and decompresses the gzip kernel there. So the load/entry
#    base is 0x40000000 with VA identity alias 0xffff000040000000.
KAIHO_BOOT_CHAINLOAD ?= 0

# Framebuffer mappings and text diagnostics. Keep enabled so on-screen logs,
# panic details, and fault reports remain available.
KAIHO_FB_MARKER ?= 1

# Colored framebuffer stage bands; these overlay the display and obscure logs.
# Keep off for normal bring-up; set to 1 only when diagnosing execution stages.
KAIHO_FB_STAGE_DEBUG ?= 0

# One-shot framebuffer calibration/orientation color tests (see kaiho_text.c).
# Keep off so diagnostic rows remain visible; set to 1 only when calibrating.
KAIHO_FB_CALIB ?= 0

# Framebuffer orientation: bit0=mirror X, bit1=mirror Y (0 normal, 1 hmirror,
# 2 vflip, 3=180). The panel scans the fb rotated vs native writes; set this to
# the value whose "F" reads correctly in the self-test (see kaiho_fb_orient_selftest).
KAIHO_FB_ORIENT ?= 0

# T2.3b real boot flow: at the end of platform_init, read boot_a + vendor_boot_a
# from UFS, inflate the GKI Image.gz, stage the FDT, and hand off to Linux via
# the ATF MTK_SIP_KERNEL_BOOT_AARCH64 SMC. Off by default so a bad boot flow
# never interferes with the bring-up console.
KAIHO_BOOT_LINUX ?= 0

# Which Android boot slot to boot when misc holds no valid boot control block:
# 0 = slot a, 1 = slot b. A BCB in misc always wins. If the chosen slot holds no
# valid Android boot image the other slot is used.
KAIHO_BOOT_SLOT ?= 0

# Enter the kernel from LK itself instead of asking ATF (see mt_boot.c). The
# 0115 SMC never returns and the device then resets with no log, so this
# compares the ATF handoff against a direct EL1 entry with x0 = DTB.
KAIHO_BOOT_DIRECT ?= 0

# Evidence-gated UFS cold initialization. When enabled, mt_ufs verifies the
# existing power/clocks, uses the stock LK legacy-SiP device reset once, then
# applies the stock DT-mapped HCI/UniPro/crypto resets in Linux's order before
# HCE. Before each LINKSTARTUP, it applies the stock LK direct-register timing
# and default DME setup, with optional vendor DME additions, then programs the
# request lists. It never uses BL2's direct PERICFG reset branch. Keep this off
# unless explicitly building it.
KAIHO_UFS_STOCK_INIT ?= 0

# The stock-LK default performs these DME operations after HCE enable and before
# LINKSTARTUP. Keep this baseline enabled for cold-init experiments.
KAIHO_UFS_STOCK_PRELINK ?= 1

# Extra MTK/BL2 pre-link writes are guarded off in stock LK's zeroed BSS.
# Enable only when explicitly testing those additional writes.
KAIHO_UFS_VENDOR_PRELINK ?= 0

# Stock LK pulses device RST_n again from its HCE retry helper. Keep that
# retry pulse opt-in so it can be tested independently from host resets.
KAIHO_UFS_RESET_DEVICE_ON_RETRY ?= 0

# Host-domain resets are not present in the stock LK retry helper.
KAIHO_UFS_HOST_RESET_ON_LINK_RETRY ?= 1

# Keep Linux DT host resets independently testable on initial HCE enable.
KAIHO_UFS_HOST_RESET_ON_HBA_ENABLE ?= 1

# Read MTK's selected link/HCE probe state without changing the link.
KAIHO_UFS_MTK_DEBUG_PROBE ?= 0

# Kaiho-only write of bit 7 in UFSHCI+0x140 before HCE enable. Stock LK has no
# reference to this register; keep the existing behavior but allow comparison.
KAIHO_UFS_MTK_XOUFS_CLK_CG ?= 1

# Probe inherited peer attributes before any HBA/reset changes, only when HCE
# and the UIC command interface are already ready.
KAIHO_UFS_PRE_HBA_PEER_PROBE ?= 0

# Stop after cold init + peer-DME verification. This is the first-stage device
# experiment: it exercises no UTP doorbell and never reaches Linux handoff.
KAIHO_UFS_INIT_ONLY ?= 0

ifeq ($(KAIHO_BOOT_CHAINLOAD),1)
MEMBASE := 0x40000000
KERNEL_BASE := 0xffff000040000000
# Diagnostic chainload build allocates no LK heap arena (see platform.c gate):
# the kernel window is LK's mb_kernel and the DTB is at 0x47c80000 (mb_dtb).
MEMBASE_ARENA := 0x47000000
MEMSIZE := 0x00800000
GLOBAL_DEFINES += KAIHO_BOOT_CHAINLOAD=1
else
MEMBASE := 0x50f00000
KERNEL_BASE := 0xffff000050f00000
# WRAP: linked at the stock lk base 0x50f00000, but the LK heap arena must NOT
# overlap kaiho's own image/stack (_start 0x50f00000, __stack 0x50f1e000,
# _end 0x50f20000). The old 0x50f00000/17MiB arena exposed the live code+stack
# as free pages, so heap_init handed back running code -> panic -> platform_halt
# (expdb14). Start the arena above the image instead: 0x52000000/16MiB ->
# 0x52000000..0x53000000, inside the mapped 0x40000000..0x80000000 "ram" window.
MEMBASE_ARENA := 0x52000000
MEMSIZE := 0x01000000
GLOBAL_DEFINES += KAIHO_BOOT_CHAINLOAD=0
endif

# Announce the personality on every build so a wrong one is visible in the build
# log, not after a flash that shows nothing.
ifeq ($(KAIHO_BOOT_CHAINLOAD),1)
$(info kaiho personality: CHAINLOAD=1 -> boot.img v4 payload at 0x40000000)
$(info kaiho   flash with `fastboot flash boot`, NEVER with `fastboot flash lk`)
else
$(info kaiho personality: CHAINLOAD=0 -> lk partition image at 0x50f00000)
$(info kaiho   pack with scripts/build-kaiho-fenrir.py, then `fastboot flash lk`)
endif

GLOBAL_DEFINES += \
	MEMBASE=$(MEMBASE) \
	KERNEL_BASE=$(KERNEL_BASE) \
	MEMBASE_ARENA=$(MEMBASE_ARENA) \
	KAIHO_FB_MARKER=$(KAIHO_FB_MARKER) \
	KAIHO_FB_STAGE_DEBUG=$(KAIHO_FB_STAGE_DEBUG) \
	KAIHO_FB_CALIB=$(KAIHO_FB_CALIB) \
	KAIHO_FB_ORIENT=$(KAIHO_FB_ORIENT) \
	KAIHO_BOOT_LINUX=$(KAIHO_BOOT_LINUX) \
	KAIHO_BOOT_SLOT=$(KAIHO_BOOT_SLOT) \
	KAIHO_BOOT_DIRECT=$(KAIHO_BOOT_DIRECT) \
	KAIHO_UFS_STOCK_INIT=$(KAIHO_UFS_STOCK_INIT) \
	KAIHO_UFS_STOCK_PRELINK=$(KAIHO_UFS_STOCK_PRELINK) \
	KAIHO_UFS_VENDOR_PRELINK=$(KAIHO_UFS_VENDOR_PRELINK) \
	KAIHO_UFS_RESET_DEVICE_ON_RETRY=$(KAIHO_UFS_RESET_DEVICE_ON_RETRY) \
	KAIHO_UFS_HOST_RESET_ON_LINK_RETRY=$(KAIHO_UFS_HOST_RESET_ON_LINK_RETRY) \
	KAIHO_UFS_HOST_RESET_ON_HBA_ENABLE=$(KAIHO_UFS_HOST_RESET_ON_HBA_ENABLE) \
	KAIHO_UFS_MTK_DEBUG_PROBE=$(KAIHO_UFS_MTK_DEBUG_PROBE) \
	KAIHO_UFS_MTK_XOUFS_CLK_CG=$(KAIHO_UFS_MTK_XOUFS_CLK_CG) \
	KAIHO_UFS_PRE_HBA_PEER_PROBE=$(KAIHO_UFS_PRE_HBA_PEER_PROBE) \
	KAIHO_UFS_INIT_ONLY=$(KAIHO_UFS_INIT_ONLY)
MODULE_SRCS += \
	$(LOCAL_DIR)/init.c

include make/module.mk
