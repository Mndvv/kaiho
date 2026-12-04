/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * UFS polled block reader (UFSHCI @ 0x11270000).
 *
 * The device boots from UFS (bl2_ext: "disable mmc0 when ufs boot"). The
 * default path preserves HCE and only rebases the request lists. The
 * opt-in KAIHO_UFS_STOCK_INIT path runs evidence-gated cold initialization:
 * verify inherited power/clock prerequisites, pulse device RST_n through the
 * stock SiP ABI, reset the DT-mapped host domains, enable HCE with bounded
 * retries, apply stock LK's direct-register timing and default DME setup,
 * optionally add vendor pre-link writes, issue DME_LINKSTARTUP, then program
 * the lists.
 * It does not request HS-G3;
 * power-mode negotiation belongs after NOP/device discovery.
 *
 * Layouts/values follow the UFSHCI 2.x spec, Linux UFS headers, and U-Boot's
 * UFS core / MediaTek variant sources. All MMIO uses
 * DRV_Reg32/DRV_WriteReg32 (they OR 0xffff000000000000); raw writel()/readl()
 * use bare physical addresses and fault under the MMU.
 */
#include <lk/debug.h>
#include <lk/err.h>
#include <string.h>
#include <arch/ops.h>
#include <arch/arm64.h>
#include <platform/mt_typedefs.h>
#include <platform/mt_reg_base.h>
#include <platform/mt_ufs.h>

#define UFSHCI_BASE 0x11270000u

/* Standard UFSHCI registers */
#define REG_CAP        0x00
#define REG_VER        0x08
#define REG_AHIT       0x18   /* auto-hibernate idle timer (0 = disabled) */
#define REG_IS         0x20
#define REG_IE         0x24
#define REG_HCS        0x30
#define REG_HCE        0x34
#define REG_UECPA      0x38
#define REG_UECDL      0x3c
#define REG_UECN       0x40
#define REG_UECT       0x44
#define REG_UECDME     0x48
#define REG_UTRIACR    0x4c
#define REG_UTRLBA     0x50
#define REG_UTRLBAU    0x54
#define REG_UTRLDBR    0x58
#define REG_UTRLCLR    0x5c
#define REG_UTRLRSR    0x60
#define REG_UTMRLBA    0x70
#define REG_UTMRLBAU   0x74
#define REG_UTMRLDBR   0x78
#define REG_UTMRLCLR   0x7c
#define REG_UTMRLRSR   0x80
#define REG_UICCMD     0x90
#define REG_UICARG1    0x94
#define REG_UICARG2    0x98
#define REG_UICARG3    0x9c

/* Legacy UFS device-reset SMC fallback: x2=0 asserts RST_n, x2=1 releases it.
 * The rock-u-oss driver's UFS_MTK_SIP_DEVICE_RESET uses a newer service ID
 * that is not supported by this device's ATF. */
#define MTK_SIP_UFS_CONTROL_LEGACY 0xC200040DULL
#define UFS_SIP_DEVICE_RESET       2u

/* MediaTek vendor registers (ufs-mediatek.h) */
#define REG_UFS_XOUFS_CTRL   0x140
#define REG_UFS_REFCLK_CTRL  0x144
#define REG_UFS_MMIO_OPT_CTRL_0 0x160
#define REG_UFS_MTK_IP_VER   0x2240
#define REG_UFS_DEBUG_SEL    0x22c0
#define REG_UFS_PROBE        0x22c8
#define REG_UFS_DEBUG_SEL_B0 0x22d0
#define REG_UFS_DEBUG_SEL_B1 0x22d4
#define REG_UFS_DEBUG_SEL_B2 0x22d8
#define REG_UFS_DEBUG_SEL_B3 0x22dc

/* Direct-register timing setup recovered from stock LK's pre-link path. */
#define UFS_STOCK_TUNE_A     0x11fa8030u
#define UFS_STOCK_TUNE_B     0x11fa8130u

#define TOP_CLK_CFG_12       0x00D0
#define TOP_CLK_CFG_12_CLR   0x00D8
#define TOP_UFS_PARENT_MASK  ((1u << 31) | (1u << 23))

#define INFRA_IFRAO2_CLR     0x00A8
#define INFRA_IFRAO2_STA     0x00AC
#define INFRA_UFS_HCI_RST_ASSERT       0x0130
#define INFRA_UFS_HCI_RST_DEASSERT     0x0134
#define INFRA_UFS_UNIPRO_RST_ASSERT    0x0140
#define INFRA_UFS_UNIPRO_RST_DEASSERT  0x0144
#define INFRA_UFS_CRYPTO_RST_ASSERT    0x0150
#define INFRA_UFS_CRYPTO_RST_DEASSERT  0x0154
#define INFRA_UFS_HCI_RST_BIT          (1u << 15)
#define INFRA_UFS_UNIPRO_RST_BIT       (1u << 7)
#define INFRA_UFS_CRYPTO_RST_BIT       (1u << 21)
/* UNIPRO_SYSCLK/TICK, UFS_SAP_BCLK, UFS, UFS_AES from rock-u-oss DT/clk driver. */
#define INFRA_UFS_GATE_MASK  ((1u << 11) | (1u << 12) | (1u << 13) | \
                              (1u << 28) | (1u << 29))

/* MT6789 PWRAP SWINF2 (rock-u-oss mtk-pmic-wrap.c, PWRAP_CAP_ARB). */
#define MT6789_PWRAP_BASE       0x10026000ULL
#define PWRAP_INIT_DONE2        0x000
#define PWRAP_WACS2_CMD         0x880
#define PWRAP_SWINF2_WDATA      0x884
#define PWRAP_SWINF2_RDATA      0x894
#define PWRAP_WACS2_VLDCLR      0x8A4
#define PWRAP_WACS2_RDATA       0x8A8
#define PWRAP_SWINF2_FSM(v)     (((v) >> 1) & 0x7u)
#define PWRAP_FSM_IDLE          0u
#define PWRAP_FSM_WFVLDCLR      6u

/* UFS vcc-supply is MT6366/MT6358 LDO_VEMC (stock DT + regulator driver). */
#define PMIC_VEMC_CON0          0x1B1C
#define PMIC_VEMC_CON1          0x1B2A
#define PMIC_VEMC_EN            (1u << 0)
#define PMIC_VEMC_QI            (1u << 15)

/* HCS bits */
#define HCS_DEVICE_PRESENT   (1u << 0)
#define HCS_UTRLRDY          (1u << 1)
#define HCS_UTMRLRDY         (1u << 2)
#define HCS_UCRDY            (1u << 3)

/* IS bits */
#define IS_UTP_TRANSFER_REQ_COMPL (1u << 0)
#define IS_UIC_ERROR              (1u << 2)
#define IS_UIC_HIBERNATE_EXIT     (1u << 5)
#define IS_UIC_HIBERNATE_ENTER    (1u << 6)
#define IS_UIC_LINK_LOST          (1u << 7)
#define IS_UIC_LINK_STARTUP       (1u << 8)
#define IS_DEVICE_FATAL_ERROR     (1u << 11)
#define IS_UIC_POWER_MODE         (1u << 4)
#define IS_UIC_COMMAND_COMPL      (1u << 10)
#define IS_CONTROLLER_FATAL_ERROR (1u << 16)
#define IS_SYSTEM_BUS_FATAL_ERROR (1u << 17)
#define IS_CRYPTO_FATAL_ERROR     (1u << 18)

#define UIC_UIC_MASK (IS_UIC_COMMAND_COMPL | IS_UIC_POWER_MODE | \
                      IS_UIC_HIBERNATE_ENTER | IS_UIC_HIBERNATE_EXIT)
#define UIC_FATAL_MASK (IS_DEVICE_FATAL_ERROR | IS_CONTROLLER_FATAL_ERROR | \
                        IS_SYSTEM_BUS_FATAL_ERROR | IS_CRYPTO_FATAL_ERROR | \
                        IS_UIC_LINK_LOST)
#define UIC_ERROR_MASK (IS_UIC_ERROR | UIC_FATAL_MASK)

/* HCE bits */
#define HCE_ENABLE  (1u << 0)

/* UIC command opcodes */
#define UIC_CMD_DME_GET          0x01
#define UIC_CMD_DME_SET          0x02
#define UIC_CMD_DME_PEER_GET     0x03
#define UIC_CMD_DME_PEER_SET     0x04
#define UIC_CMD_DME_POWERON      0x10
#define UIC_CMD_DME_ENABLE       0x12
#define UIC_CMD_DME_RESET        0x14
#define UIC_CMD_DME_ENDPOINTRESET 0x15
#define UIC_CMD_DME_LINK_STARTUP 0x16
#define UIC_CMD_DME_HIBER_EXIT   0x18

/* UIC argument encoding: MIB attribute << 16 | selector */
#define UIC_ARG_MIB(attr)          ((((attr) & 0xffffu) << 16))
#define UIC_ARG_MIB_SEL(attr,sel)  ((((attr) & 0xffffu) << 16) | ((sel) & 0xffffu))

/* UniPro attributes (unipro.h) */
#define PA_LOCAL_TX_LCC_ENABLE  0x155E
#define PA_ACTIVETXDATALANES    0x1560
#define PA_CONNECTEDTXDATALANES 0x1561
#define PA_TXGEAR               0x1568
#define PA_TXTERMINATION        0x1569
#define PA_HSSERIES             0x156A
#define PA_PWRMODE              0x1571
#define PA_ACTIVERXDATALANES    0x1580
#define PA_CONNECTEDRXDATALANES 0x1581
#define PA_RXGEAR               0x1583
#define PA_RXTERMINATION        0x1584

/* PA power modes (UFS) and HS gear rate series. */
#define PWR_FAST_MODE      1
#define PWR_SLOW_MODE      0
#define PWR_FASTAUTO_MODE  4
#define PA_HS_MODE_B       2
#define UFS_HS_G3          3
#define UFS_PWM_G1         1

/* HCS bits 10:8 = UPMCRS (UIC power mode change status). 1 = PWR_LOCAL. */
#define HCS_UPMCRS_MASK    0x700u
#define UPMCRS_PWR_LOCAL   0x100u
#define VS_SAVEPOWERCONTROL     0xD0A6
#define VS_UNIPROPOWERDOWNCONTROL 0xD0A8
#define VS_DEBUGCLOCKENABLE     0xD0A1
/* MTK vendor power-mode tuning attribute: bl2_ext's ufshcd_change_power_mode
 * writes 0x13c here (attribute id 0xd0a6 + 0x0f as encoded in the binary). */
#define VS_MTK_PWRMODE_TUNE     0xD0B5

/* PA-layer attributes used by the vendor ufs_mtk_pre_pwr_change() sequence. */
#define PA_MINRXTRAILINGCLOCKS  0x1543
#define PA_TXTRAILINGCLOCKS     0x1564
#define PA_SCRAMBLING           0x1585
#define PA_PWRMODEUSERDATA0     0x15B0
#define PA_PWRMODEUSERDATA3     0x15B3
#define PA_PWRMODEUSERDATA4     0x15B4
#define PA_PWRMODEUSERDATA5     0x15B5
#define PA_TXHSADAPTTYPE        0x15D4
#define PA_ADAPT                3

/* Overall command status */
#define OCS_SUCCESS 0x0

/* UPIU */
#define UPIU_TRANSACTION_COMMAND 0x01
#define UPIU_CMD_FLAGS_READ 0x40
#define UPIU_CMD_FLAGS_WRITE 0x20

/* The UPIU header is a big-endian structure (dword_0..2 are __be32). */
#define UPIU_HEADER_DWORD(b3, b2, b1, b0) \
    __builtin_bswap32((uint32_t)((((uint32_t)(b3)) << 24) | (((uint32_t)(b2)) << 16) | \
                                  (((uint32_t)(b1)) << 8) | ((uint32_t)(b0))))

#define MAX_PRDT_ENTRY (128u * 1024u)

struct __attribute__((packed)) ufs_utrd {
    uint32_t dw0;
    uint32_t dw1;
    uint32_t dw2;   /* OCS in low byte on completion */
    uint32_t dw3;
    uint32_t ucd_lo;
    uint32_t ucd_hi;
    uint16_t rsp_upiu_len;
    uint16_t rsp_upiu_off;
    uint16_t prdt_len;
    uint16_t prdt_off;
};

struct __attribute__((packed)) ufs_utmrd {
    uint32_t dw0;
    uint32_t dw1;
    uint32_t dw2;
    uint32_t dw3;
};

struct __attribute__((packed)) ufs_sg_entry {
    uint32_t base_lo;
    uint32_t base_hi;
    uint32_t reserved;
    uint32_t size;
};

struct __attribute__((packed)) ufs_upiu_req {
    uint32_t hdr_dw0;
    uint32_t hdr_dw1;
    uint32_t hdr_dw2;
    uint32_t exp_data_len;   /* BE */
    uint8_t cdb[16];
    uint8_t reserved[480];   /* pad to the 512-byte command UPIU */
};

#define UCD_SIZE 512

struct __attribute__((packed)) ufs_ucd {
    uint8_t cmd_upiu[UCD_SIZE];
    uint8_t rsp_upiu[UCD_SIZE];
    struct ufs_sg_entry prd[128];
};

static struct ufs_utrd g_utrd[32] __attribute__((aligned(1024)));
static struct ufs_utmrd g_utmrd[8] __attribute__((aligned(1024)));
static struct ufs_ucd g_ucd __attribute__((aligned(1024)));

/* Bounce buffer for misaligned reads (1 MiB, block-aligned). */
#define UFS_BOUNCE_BYTES (1024u * 1024u)
static uint8_t g_bounce[UFS_BOUNCE_BYTES] __attribute__((aligned(4096)));

static uint8_t *mt_ufs_bounce(uint32_t nblocks) {
    if ((size_t)nblocks * 4096u > UFS_BOUNCE_BYTES)
        return 0;
    return g_bounce;
}

static uint32_t g_last_ocs;
static uint32_t g_last_is;
static uint32_t g_last_dbr;     /* UTRLDBR at the last failed transfer */
static uint32_t g_last_rsp;
static uint32_t g_last_hcs;
static uint32_t g_last_diag;    /* hiber-exit rc (low byte) | active lanes << 8 */
static uint32_t g_last_tur_ocs;
static uint32_t g_last_tur_rsp;
static uint32_t g_last_pwr_rc;  /* (gear-set rc << 4) | (PA_PWRMODE rc) */
static uint32_t g_init_stage;   /* 0=ok, >0 = failing init step */
static uint32_t g_last_uic_rc;  /* last UIC command result code (UICARG2[7:0]) */
static uint32_t g_last_uic_phase;
static uint32_t g_uic_err_valid;
static uint32_t g_uic_uec_valid;
static uint32_t g_uic_err_cmd;
static uint32_t g_uic_err_arg1;
static uint32_t g_uic_err_arg2;
static uint32_t g_uic_err_arg3;
static uint32_t g_uic_err_hcs;
static uint32_t g_uic_err_uecpa;
static uint32_t g_uic_err_uecdl;
static uint32_t g_uic_err_uecn;
static uint32_t g_uic_err_uect;
static uint32_t g_uic_err_uecdme;
static uint32_t g_pwr_uic_rc;   /* UICARG2 result code of the PA_PWRMODE DME_SET */
/* Link-startup handshake trace. UFSHCI reports a UIC command either as
 * UIC_COMMAND_COMPL (result code in UICARG2[7:0]) or, when the PA aborts it,
 * as UIC_ERROR with no completion. Sampling the wait window records which
 * happened and when, so a failure can be attributed to the handshake stage. */
static uint32_t g_ls_first_is;      /* first non-zero IS sample in the wait */
static uint32_t g_ls_first_hcs;     /* HCS at that sample */
static uint32_t g_ls_first_us;      /* time of that sample, microseconds */
static uint32_t g_ls_seen_is;       /* OR of every IS sample seen */
static uint32_t g_ls_err_is;        /* IS sample that first carried UIC_ERROR */
static uint32_t g_ls_err_us;
static uint32_t g_ls_err_hcs;
static uint32_t g_ls_compl_us;      /* time UIC_COMMAND_COMPL arrived, 0xffffffff if never */
static uint32_t g_ls_rc;            /* UICARG2[7:0] of the completion, if any */
static uint32_t g_ls_traced;        /* first LINKSTARTUP attempt is the one traced */
static uint32_t g_prelink_fail; /* bitmask of failed pre-link operations */
static int g_prelink_first_rc;
static int g_link_rc;
static uint32_t g_link_hcs;
static uint32_t g_topclk_before;
static uint32_t g_topclk_after;
static uint32_t g_infraclk_before;
static uint32_t g_infraclk_after;
static uint32_t g_refclk_state;
static uint32_t g_peer_before_clk;
static uint32_t g_peer_after_clk;
static uint32_t g_peer_after_vcc;
static uint32_t g_peer_after_link;
#if KAIHO_UFS_PRE_HBA_PEER_PROBE
static uint32_t g_pre_hba_hcs;
static uint32_t g_pre_hba_hce;
static uint32_t g_pre_hba_is;
static uint32_t g_pre_hba_peer_mask;
static uint32_t g_pre_hba_peer_values[3];
static int g_pre_hba_peer_rc[3];
static int g_pre_hba_peer_attempted;
#endif
static uint32_t g_pwrap_init;
static uint32_t g_vemc_con0_before;
static uint32_t g_vemc_con0_after;
static uint32_t g_vemc_con1_before;
static uint32_t g_vemc_con1_after;
static int g_vcc_rc;
static int64_t g_device_reset_assert_rc;
static int64_t g_device_reset_deassert_rc;
static int g_host_reset_done;
static uint32_t g_retry_device_reset_count;
static uint32_t g_link_retry_host_reset_count;
#if KAIHO_UFS_MTK_DEBUG_PROBE
static uint32_t g_mtk_hw_ver;
static uint32_t g_mtk_probe_before;
static uint32_t g_mtk_probe_after_hba;
static uint32_t g_mtk_probe_after;
static int g_mtk_probe_before_valid;
static int g_mtk_probe_after_hba_valid;
static int g_mtk_probe_after_valid;
#endif

static inline uint32_t ureg(uint32_t off) {
    return DRV_Reg32(UFSHCI_BASE + off);
}
static inline void uwreg(uint32_t off, uint32_t val) {
    DRV_WriteReg32(UFSHCI_BASE + off, val);
}
static inline uint64_t kva_to_pa(const void *p) {
    return ((uint64_t)(uintptr_t)p) - 0xffff000000000000ULL;
}

/* On-screen progress markers (bring-up): each init step draws to its own row
 * so the last visible row names the step that hung. */
extern void kaiho_status(uint32_t row, const char *s);

/* Delays use the ARM generic timer (CNTPCT_EL0) — a CPU system counter that
 * is always present at EL1 and independent of any SoC clock gate (the GPT4
 * free-run counter proved unreliable here: the init steps took seconds). The
 * iteration guard keeps every delay bounded no matter what. */
static inline uint64_t ufs_cnt(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v));
    return v;
}
static inline uint32_t ufs_cnt_hz(void) {
    uint32_t f = (uint32_t)ARM64_READ_SYSREG(cntfrq_el0);
    return f ? f : 13000000u;
}
static void ufs_udelay(uint32_t us) {
    uint64_t ticks = ((uint64_t)us * ufs_cnt_hz()) / 1000000u;
    uint64_t t0 = ufs_cnt();
    uint32_t guard = 2000000000u;
    while ((ufs_cnt() - t0) < ticks && guard--) { ; }
}
static void ufs_mdelay(uint32_t ms) {
    ufs_udelay(ms * 1000u);
}

static __attribute__((noinline)) int64_t ufs_sip_device_reset(uint32_t high) {
    register uint64_t x0 __asm__("x0") = MTK_SIP_UFS_CONTROL_LEGACY;
    register uint64_t x1 __asm__("x1") = UFS_SIP_DEVICE_RESET;
    register uint64_t x2 __asm__("x2") = high;
    register uint64_t x3 __asm__("x3") = 0;
    register uint64_t x4 __asm__("x4") = 0;
    register uint64_t x5 __asm__("x5") = 0;
    register uint64_t x6 __asm__("x6") = 0;
    register uint64_t x7 __asm__("x7") = 0;

    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
                       "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14",
                       "x15", "x16", "x17", "cc", "memory");
    return (int64_t)x0;
}

static void ufs_mtk_host_reset(void) {
    kaiho_status(2, "L ufs: host reset");
    /* Stock DT describes set/clear registers but provides no reset readback. */
    DRV_WriteReg32(INFRACFG_AO_BASE + INFRA_UFS_HCI_RST_ASSERT,
                   INFRA_UFS_HCI_RST_BIT);
    DRV_WriteReg32(INFRACFG_AO_BASE + INFRA_UFS_CRYPTO_RST_ASSERT,
                   INFRA_UFS_CRYPTO_RST_BIT);
    DRV_WriteReg32(INFRACFG_AO_BASE + INFRA_UFS_UNIPRO_RST_ASSERT,
                   INFRA_UFS_UNIPRO_RST_BIT);
    __asm__ volatile("dsb sy" ::: "memory");
    ufs_udelay(100);
    DRV_WriteReg32(INFRACFG_AO_BASE + INFRA_UFS_UNIPRO_RST_DEASSERT,
                   INFRA_UFS_UNIPRO_RST_BIT);
    DRV_WriteReg32(INFRACFG_AO_BASE + INFRA_UFS_CRYPTO_RST_DEASSERT,
                   INFRA_UFS_CRYPTO_RST_BIT);
    DRV_WriteReg32(INFRACFG_AO_BASE + INFRA_UFS_HCI_RST_DEASSERT,
                   INFRA_UFS_HCI_RST_BIT);
    __asm__ volatile("dsb sy" ::: "memory");
    g_host_reset_done = 1;
}

uint32_t mt_ufs_last_ocs(void) { return g_last_ocs; }
uint32_t mt_ufs_last_is(void) { return g_last_is; }
uint32_t mt_ufs_last_dbr(void) { return g_last_dbr; }
uint32_t mt_ufs_last_rsp(void) { return g_last_rsp; }
uint32_t mt_ufs_last_hcs(void) { return g_last_hcs; }
uint32_t mt_ufs_last_diag(void) { return g_last_diag; }
uint32_t mt_ufs_last_tur_ocs(void) { return g_last_tur_ocs; }
uint32_t mt_ufs_last_tur_rsp(void) { return g_last_tur_rsp; }
uint32_t mt_ufs_init_stage(void) { return g_init_stage; }
uint32_t mt_ufs_last_uic_rc(void) { return g_last_uic_rc; }
uint32_t mt_ufs_last_pwr_uic_rc(void) { return g_pwr_uic_rc; }

static int ufs_wait_reg(uint32_t reg, uint32_t mask, uint32_t val, uint32_t ms) {
    for (uint32_t i = 0; i <= ms; i++) {
        if ((ureg(reg) & mask) == val)
            return 0;
        ufs_mdelay(1);
    }
    return -1;
}

/* ---- UIC command ------------------------------------------------------ */
static void uic_capture_error(uint32_t is) {
    g_last_is = is;
    g_uic_err_valid = 1;
    g_uic_err_cmd = ureg(REG_UICCMD);
    g_uic_err_arg1 = ureg(REG_UICARG1);
    g_uic_err_arg2 = ureg(REG_UICARG2);
    g_uic_err_arg3 = ureg(REG_UICARG3);
    g_uic_err_hcs = ureg(REG_HCS);
}

static int uic_send(uint32_t cmd, uint32_t a1, uint32_t a2, uint32_t a3) {
    g_last_uic_rc = 0xff;
    g_last_uic_phase = 0;
    g_uic_err_valid = 0;
    /* LINKSTARTUP is the command whose outcome the bring-up depends on, so its
     * wait window is sampled and a PA error there is not treated as final until
     * the completion bit has had its chance to arrive. */
    const int trace_ls = (cmd == UIC_CMD_DME_LINK_STARTUP && !g_ls_traced);
    if (trace_ls) {
        g_ls_traced = 1;
        g_ls_first_is = 0;
        g_ls_first_hcs = 0;
        g_ls_first_us = 0;
        g_ls_seen_is = 0;
        g_ls_err_is = 0;
        g_ls_err_us = 0;
        g_ls_err_hcs = 0;
        g_ls_compl_us = 0xffffffffu;
        g_ls_rc = 0xff;
    }
    if (!(ureg(REG_HCS) & HCS_UCRDY)) {
        g_last_uic_phase = 1;
        return -1;
    }

    uint32_t stale_is = ureg(REG_IS);
    if (stale_is & UIC_FATAL_MASK) {
        g_last_uic_phase = 2;
        uic_capture_error(stale_is);
        return -2;
    }

    /* Clear stale status first: otherwise a leftover UIC completion bit makes
     * the poll below return "success" immediately and the command is silently
     * ignored (this masked the PA_PWRMODE change). */
    uwreg(REG_IS, stale_is);

    uwreg(REG_UICARG1, a1);
    uwreg(REG_UICARG2, a2);
    uwreg(REG_UICARG3, a3);
    uwreg(REG_UICCMD, cmd & 0xff);

    uint32_t err_is = 0;
    uint32_t err_us = 0;
    uint32_t err_hcs = 0;
    for (uint32_t i = 0; i < 2000; i++) {
        uint32_t is = ureg(REG_IS);
        if (trace_ls) {
            g_ls_seen_is |= is;
            if (is && !g_ls_first_is) {
                g_ls_first_is = is;
                g_ls_first_hcs = ureg(REG_HCS);
                g_ls_first_us = i * 100u;
            }
        }
        if (is & UIC_FATAL_MASK) {
            g_last_uic_phase = 3;
            uic_capture_error(is);
            uwreg(REG_IS, is);
            return -2;
        }
        if (is & UIC_UIC_MASK) {
            uwreg(REG_IS, is);
            /* UFSHCI: UICARG2[7:0] carries the UIC command result code. The
             * vendor driver folds it into its return value, so a "completed"
             * command can still have been rejected by the UniPro. */
            g_last_uic_rc = ureg(REG_UICARG2) & 0xffu;
            g_last_uic_phase = 4;
            if (trace_ls) {
                g_ls_compl_us = i * 100u;
                g_ls_rc = g_last_uic_rc;
            }
            return g_last_uic_rc ? (int)g_last_uic_rc : 0;
        }
        if (is & IS_UIC_ERROR) {
            if (cmd != UIC_CMD_DME_LINK_STARTUP) {
                g_last_uic_phase = 3;
                uic_capture_error(is);
                uwreg(REG_IS, is);
                return -2;
            }
            /* Device evidence (C7C0DBAA candidate): LINKSTARTUP raises
             * UIC_ERROR ~1 ms in and completes with result 0 at ~18 ms.
             * Waiting through the error is what turns link=0; only the
             * completion bit is authoritative here. */
            if (!err_is) {
                err_is = is;
                err_us = i * 100u;
                err_hcs = ureg(REG_HCS);
                g_ls_err_is = is;
                g_ls_err_us = err_us;
                g_ls_err_hcs = err_hcs;
            }
            uwreg(REG_IS, is);
        }
        ufs_udelay(100);
    }
    if (err_is) {
        g_last_uic_phase = 3;
        uic_capture_error(err_is);
        return -2;
    }
    g_last_uic_phase = 5;
    return -3;
}

/* DME_GET: value is returned in UICARG3. */
static int dme_get(uint32_t attr, uint32_t sel, uint32_t *val) {
    int r = uic_send(UIC_CMD_DME_GET, UIC_ARG_MIB_SEL(attr, sel), 0, 0);
    if (r == 0 && val)
        *val = ureg(REG_UICARG3);
    return r;
}
static int dme_set(uint32_t attr, uint32_t sel, uint32_t val) {
    return uic_send(UIC_CMD_DME_SET, UIC_ARG_MIB_SEL(attr, sel), 0, val);
}
static int dme_peer_get(uint32_t attr, uint32_t sel, uint32_t *val) {
    int r = uic_send(UIC_CMD_DME_PEER_GET, UIC_ARG_MIB_SEL(attr, sel), 0, 0);
    if (r == 0 && val)
        *val = ureg(REG_UICARG3);
    return r;
}
static int dme_peer_set(uint32_t attr, uint32_t sel, uint32_t val) {
    return uic_send(UIC_CMD_DME_PEER_SET, UIC_ARG_MIB_SEL(attr, sel), 0, val);
}

status_t mt_ufs_probe(void) {
    /* Only standard UFSHCI registers here. Vendor registers (0x140+, 0x2240+)
     * may live in a gated clock domain and can bus-hang if accessed early. */
    uint32_t cap = ureg(REG_CAP);
    uint32_t ver = ureg(REG_VER);
    uint32_t hcs = ureg(REG_HCS);
    uint32_t hce = ureg(REG_HCE);
    g_last_hcs = hcs;

    dprintf(CRITICAL, "ufs: CAP=0x%08x VER=0x%08x HCS=0x%08x HCE=0x%08x\n",
            cap, ver, hcs, hce);
    if (ver == 0xffffffff || ver == 0) {
        dprintf(CRITICAL, "ufs: VER invalid — UFS block not responding\n");
        return ERR_NOT_FOUND;
    }
    return NO_ERROR;
}

static int ufs_hce_enable_once(void) {
#if KAIHO_UFS_MTK_XOUFS_CLK_CG
    kaiho_status(2, "L ufs: xoufs quirk");
    /* MTK: turn on CLK_CG early to bypass the abnormal ERR_CHK host hang. */
    uwreg(REG_UFS_XOUFS_CTRL, ureg(REG_UFS_XOUFS_CTRL) | 0x80);
#else
    kaiho_status(2, "L ufs: xoufs bit7=skip");
#endif

    uwreg(REG_HCE, HCE_ENABLE);
    ufs_mdelay(1);
    if (ufs_wait_reg(REG_HCE, HCE_ENABLE, HCE_ENABLE, 500) != 0)
        return -1;

    /* This driver polls REG_IS and has no UFS IRQ handler. */
    uwreg(REG_IE, 0);
    return 0;
}

static void ufs_reset_device(void) {
    g_device_reset_assert_rc = ufs_sip_device_reset(0);
    ufs_udelay(10);
    g_device_reset_deassert_rc = ufs_sip_device_reset(1);
    ufs_mdelay(10);
}

/* Use LK's legacy SiP for device RST_n and the kernel's DT-mapped host-reset
 * sequence; never copy BL2's direct PERICFG device-reset write into BL33. */
static int ufs_hba_enable(void) {
    kaiho_status(2, "L ufs: hba_enable (stop)");
    if (ureg(REG_HCE) & HCE_ENABLE) {
        uwreg(REG_HCE, 0);
        if (ufs_wait_reg(REG_HCE, HCE_ENABLE, 0, 10)) {
            dprintf(CRITICAL, "ufs: HCE stop failed (HCE=0x%x)\n", ureg(REG_HCE));
            return -1;
        }
        ufs_mdelay(5);
    }

    kaiho_status(2, "L ufs: device reset");
    ufs_reset_device();

    for (unsigned int attempt = 0; attempt < 3; attempt++) {
        if (attempt != 0) {
            kaiho_status(2, "L ufs: HCE retry stop");
            uwreg(REG_HCE, 0);
            if (ufs_wait_reg(REG_HCE, HCE_ENABLE, 0, 10) != 0)
                return -1;
            ufs_mdelay(10);
        }

#if KAIHO_UFS_HOST_RESET_ON_HBA_ENABLE
        ufs_mtk_host_reset();
#endif
        kaiho_status(2, "L ufs: hba_enable (start)");
        if (ufs_hce_enable_once() == 0)
            return 0;
        dprintf(CRITICAL, "ufs: HCE attempt %u failed (HCE=0x%x)\n",
                attempt + 1, ureg(REG_HCE));
    }

    dprintf(CRITICAL, "ufs: HCE enable failed (HCE=0x%x)\n", ureg(REG_HCE));
    return -1;
}

#if KAIHO_UFS_STOCK_PRELINK || KAIHO_UFS_VENDOR_PRELINK
static void prelink_record(int rc, unsigned int bit) {
    if (rc == 0)
        return;
    g_prelink_fail |= 1u << bit;
    if (g_prelink_first_rc == 0)
        g_prelink_first_rc = rc;
}
#endif

static void ufs_stock_phy_timing(void) {
    uint32_t reg = DRV_Reg32(UFS_STOCK_TUNE_A);
    uint32_t rate = ((reg >> 24) & 0x1fu) + (reg >> 29);
    uint32_t t0 = ((rate + 2u) * 3u + 2u) >> 2;
    uint32_t t1 = (((rate + 4u) >> 2) + 6u) & 7u;
    uint32_t t2 = ((rate + 5u) / 6u + 6u) & 7u;
    uint32_t t3 = ((((rate + 2u) * 5u + 3u) & 0xffu) / 6u) & 0x1fu;

    DRV_WriteReg32(UFS_STOCK_TUNE_A,
                   (reg & 0xffff0000u) | (t2 << 13) | (t2 << 5) |
                   t3 | (t3 << 8));
    DRV_WriteReg32(UFS_STOCK_TUNE_A + 4u,
                   t0 | (t1 << 16) | (t1 << 20) | (t0 << 8));

    reg = DRV_Reg32(UFS_STOCK_TUNE_B);
    rate = ((reg >> 24) & 0x1fu) + (reg >> 29);
    t0 = ((rate + 2u) * 3u + 2u) >> 2;
    t1 = ((rate + 5u) / 6u + 6u) & 7u;
    t2 = (((rate + 4u) >> 2) + 6u) & 7u;
    t3 = ((((rate + 2u) * 5u + 3u) & 0xffu) / 6u) & 0x1fu;

    DRV_WriteReg32(UFS_STOCK_TUNE_B,
                   (reg & 0xffff0000u) | (t1 << 13) | (t1 << 5) |
                   t3 | (t3 << 8));
    DRV_WriteReg32(UFS_STOCK_TUNE_B + 4u,
                   t0 | (t2 << 16) | (t2 << 20) | (t0 << 8));
}

#if KAIHO_UFS_STOCK_PRELINK
static void ufs_stock_pre_link(void) {
    kaiho_status(2, "L ufs: stock pre-link");
    uint32_t spc = 0;
    int r = dme_get(VS_SAVEPOWERCONTROL, 0, &spc);
    prelink_record(r, 0);
    if (r == 0) {
        spc &= ~(1u << 6);
        prelink_record(dme_set(VS_SAVEPOWERCONTROL, 0, spc), 1);
    }

    prelink_record(dme_set(PA_SCRAMBLING, 0, 0), 2);

    r = dme_get(VS_SAVEPOWERCONTROL, 0, &spc);
    prelink_record(r, 3);
    if (r == 0) {
        spc &= ~0x0du;
        prelink_record(dme_set(VS_SAVEPOWERCONTROL, 0, spc), 4);
    }

    uint32_t dce = 0;
    r = dme_get(VS_DEBUGCLOCKENABLE, 0, &dce);
    prelink_record(r, 5);
    if (r == 0)
        prelink_record(dme_set(VS_DEBUGCLOCKENABLE, 0, dce | (1u << 5)), 6);
}
#endif

#if KAIHO_UFS_VENDOR_PRELINK
static void ufs_pre_link(void) {
    kaiho_status(2, "L ufs: vendor pre-link");
    prelink_record(dme_set(VS_UNIPROPOWERDOWNCONTROL, 0, 0), 8);
    prelink_record(dme_set(PA_LOCAL_TX_LCC_ENABLE, 0, 0), 9);
    prelink_record(dme_set(VS_MTK_PWRMODE_TUNE, 0, 0x13c), 10);
}
#endif

static int ufs_link_startup(void) {
    int rc = -1;
    g_uic_uec_valid = 0;

    for (unsigned int attempt = 0; attempt < 3; attempt++) {
        g_prelink_fail = 0;
        g_prelink_first_rc = 0;
        kaiho_status(2, "L ufs: stock phy timing");
        ufs_stock_phy_timing();
#if KAIHO_UFS_STOCK_PRELINK
        ufs_stock_pre_link();
#endif
#if KAIHO_UFS_VENDOR_PRELINK
        ufs_pre_link();
#endif
        if (g_prelink_fail != 0)
            return g_prelink_first_rc ? g_prelink_first_rc : -1;

        kaiho_status(2, "L ufs: link_startup cmd");
        rc = uic_send(UIC_CMD_DME_LINK_STARTUP, 0, 0, 0);
        if (rc == 0) {
            for (unsigned int waited = 0; waited < 50; waited++) {
                if (ureg(REG_HCS) & HCS_DEVICE_PRESENT) {
                    g_link_hcs = ureg(REG_HCS);
                    return 0;
                }
                ufs_mdelay(1);
            }
            rc = -4;
        }

        /* Kernel HCE_PRE repeats the host-domain reset before HCE retries. */
        if (attempt + 1 < 3) {
            if (ureg(REG_HCE) & HCE_ENABLE)
                uwreg(REG_HCE, 0);
            if (ufs_wait_reg(REG_HCE, HCE_ENABLE, 0, 10) != 0)
                return -5;
            ufs_mdelay(10);
#if KAIHO_UFS_RESET_DEVICE_ON_RETRY
            kaiho_status(2, "L ufs: retry device reset");
            ufs_reset_device();
            g_retry_device_reset_count++;
#endif
#if KAIHO_UFS_HOST_RESET_ON_LINK_RETRY
            ufs_mtk_host_reset();
            g_link_retry_host_reset_count++;
#endif
            if (ufs_hce_enable_once() != 0)
                return -6;
        }
    }

    g_link_hcs = ureg(REG_HCS);
    /* UECPA is cleared by read; defer its diagnostic snapshot until retries end. */
    g_uic_err_uecpa = ureg(REG_UECPA);
    g_uic_err_uecdl = ureg(REG_UECDL);
    g_uic_err_uecn = ureg(REG_UECN);
    g_uic_err_uect = ureg(REG_UECT);
    g_uic_err_uecdme = ureg(REG_UECDME);
    g_uic_uec_valid = 1;
    return rc;
}

/* Peer reachability probe: all three must return UIC result 0. */
static uint32_t ufs_peer_probe(uint32_t *values, int *results) {
    static const uint32_t attrs[3] = {PA_PWRMODE, PA_TXGEAR, PA_RXGEAR};
    uint32_t discard = 0, ok = 0;

    for (unsigned int i = 0; i < 3; i++) {
        uint32_t *value = values ? &values[i] : &discard;
        if (values)
            values[i] = 0xffffffffu;
        int rc = dme_peer_get(attrs[i], 0, value);
        if (results)
            results[i] = rc;
        if (rc == 0)
            ok |= 1u << (2u - i);
    }
    return ok;
}

/* Enable exactly the clocks listed in the stock UFS DT node. MediaTek set/clr
 * gates are active-high disable bits, so enabling means writing the mask to the
 * corresponding CLR register. Parent gates first, then the five infra gates. */
static void ufs_mtk_enable_clocks(void) {
    g_topclk_before = DRV_Reg32(TOPCKGEN_BASE + TOP_CLK_CFG_12);
    g_infraclk_before = DRV_Reg32(INFRACFG_AO_BASE + INFRA_IFRAO2_STA);
    g_refclk_state = ureg(REG_UFS_REFCLK_CTRL);

    DRV_WriteReg32(TOPCKGEN_BASE + TOP_CLK_CFG_12_CLR,
                   TOP_UFS_PARENT_MASK);
    DRV_WriteReg32(INFRACFG_AO_BASE + INFRA_IFRAO2_CLR,
                   INFRA_UFS_GATE_MASK);
    __asm__ volatile("dsb sy" ::: "memory");
    ufs_udelay(10);

    g_topclk_after = DRV_Reg32(TOPCKGEN_BASE + TOP_CLK_CFG_12);
    g_infraclk_after = DRV_Reg32(INFRACFG_AO_BASE + INFRA_IFRAO2_STA);
}

#if KAIHO_UFS_MTK_DEBUG_PROBE
static uint32_t ufs_mtk_probe_snapshot(uint32_t hw_ver) {
    uint32_t debug_sel = ureg(REG_UFS_DEBUG_SEL);
    uint32_t debug_b0 = 0, debug_b1 = 0, debug_b2 = 0, debug_b3 = 0;
    int extended = ((hw_ver >> 16) & 0xffu) >= 0x36u;

    if (extended) {
        debug_b0 = ureg(REG_UFS_DEBUG_SEL_B0);
        debug_b1 = ureg(REG_UFS_DEBUG_SEL_B1);
        debug_b2 = ureg(REG_UFS_DEBUG_SEL_B2);
        debug_b3 = ureg(REG_UFS_DEBUG_SEL_B3);
        uwreg(REG_UFS_DEBUG_SEL, 0x00820820u);
        uwreg(REG_UFS_DEBUG_SEL_B0, 0);
        uwreg(REG_UFS_DEBUG_SEL_B1, 0x55555555u);
        uwreg(REG_UFS_DEBUG_SEL_B2, 0xaaaaaaaau);
        uwreg(REG_UFS_DEBUG_SEL_B3, 0xffffffffu);
    } else {
        uwreg(REG_UFS_DEBUG_SEL, 0x20u);
    }

    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t probe = ureg(REG_UFS_PROBE);

    uwreg(REG_UFS_DEBUG_SEL, debug_sel);
    if (extended) {
        uwreg(REG_UFS_DEBUG_SEL_B0, debug_b0);
        uwreg(REG_UFS_DEBUG_SEL_B1, debug_b1);
        uwreg(REG_UFS_DEBUG_SEL_B2, debug_b2);
        uwreg(REG_UFS_DEBUG_SEL_B3, debug_b3);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    return probe;
}
#endif

static inline uint32_t pwrap_reg(uint32_t off) {
    return DRV_Reg32(MT6789_PWRAP_BASE + off);
}

static inline void pwrap_wreg(uint32_t off, uint32_t val) {
    DRV_WriteReg32(MT6789_PWRAP_BASE + off, val);
}

static int pwrap_wait_fsm(uint32_t wanted) {
    for (unsigned int waited = 0; waited < 10000; waited += 10) {
        if (PWRAP_SWINF2_FSM(pwrap_reg(PWRAP_WACS2_RDATA)) == wanted)
            return 0;
        ufs_udelay(10);
    }
    return -1;
}

static int pwrap_read16(uint32_t addr, uint32_t *value) {
    uint32_t fsm = PWRAP_SWINF2_FSM(pwrap_reg(PWRAP_WACS2_RDATA));
    if (fsm == PWRAP_FSM_WFVLDCLR)
        pwrap_wreg(PWRAP_WACS2_VLDCLR, 1);
    if (pwrap_wait_fsm(PWRAP_FSM_IDLE) != 0)
        return -1;

    pwrap_wreg(PWRAP_WACS2_CMD, addr);
    if (pwrap_wait_fsm(PWRAP_FSM_WFVLDCLR) != 0)
        return -2;
    *value = pwrap_reg(PWRAP_SWINF2_RDATA) & 0xffffu;
    pwrap_wreg(PWRAP_WACS2_VLDCLR, 1);
    return pwrap_wait_fsm(PWRAP_FSM_IDLE);
}

/* Read-only VEMC probe. The PMIC wrapper's command/valid-clear registers are
 * touched as required to read the PMIC, but this function sends no PMIC write
 * and cannot change VEMC's enable state or voltage selector. */
static int ufs_mtk_probe_vcc(void) {
    int r0, r1;
    g_pwrap_init = pwrap_reg(PWRAP_INIT_DONE2);
    if ((g_pwrap_init & 1u) == 0)
        return -10;

    r0 = pwrap_read16(PMIC_VEMC_CON0, &g_vemc_con0_before);
    r1 = pwrap_read16(PMIC_VEMC_CON1, &g_vemc_con1_before);
    if (r0 != 0)
        return r0;
    if (r1 != 0)
        return r1;

    g_vemc_con0_after = g_vemc_con0_before;
    g_vemc_con1_after = g_vemc_con1_before;
    return 0;
}

/* Observation-only platform probe. It intentionally sends neither UIC nor
 * PMIC write commands. Link recovery is deferred until this tells us whether
 * VEMC was actually lost across the bl2 -> kaiho handoff. */
static void ufs_platform_probe(void) {
    g_prelink_fail = 0;
    g_prelink_first_rc = 0;
    g_link_rc = 0;
    g_link_hcs = ureg(REG_HCS);
    g_topclk_before = DRV_Reg32(TOPCKGEN_BASE + TOP_CLK_CFG_12);
    g_topclk_after = g_topclk_before;
    g_infraclk_before = DRV_Reg32(INFRACFG_AO_BASE + INFRA_IFRAO2_STA);
    g_infraclk_after = g_infraclk_before;
    /* Vendor registers can bus-hang while either clock domain is gated. */
    if (!(g_topclk_before & TOP_UFS_PARENT_MASK) &&
        !(g_infraclk_before & INFRA_UFS_GATE_MASK)) {
        g_refclk_state = ureg(REG_UFS_REFCLK_CTRL);
#if KAIHO_UFS_MTK_DEBUG_PROBE
        g_mtk_hw_ver = ureg(REG_UFS_MTK_IP_VER);
        g_mtk_probe_before = ufs_mtk_probe_snapshot(g_mtk_hw_ver);
        g_mtk_probe_before_valid = 1;
#endif
    } else {
        g_refclk_state = 0xffffffffu;
#if KAIHO_UFS_MTK_DEBUG_PROBE
        g_mtk_probe_before_valid = 0;
#endif
    }
    g_peer_before_clk = 0;
    g_peer_after_clk = 0;
    g_vcc_rc = ufs_mtk_probe_vcc();
    g_peer_after_vcc = 0;
    g_peer_after_link = 0;
}

static int ufs_platform_prereqs_ok(void) {
    if (g_topclk_before & TOP_UFS_PARENT_MASK)
        return -1;
    if (g_infraclk_before & INFRA_UFS_GATE_MASK)
        return -2;
    if ((g_refclk_state & 3u) != 3u)
        return -3;
    if (g_vcc_rc != 0 || !(g_vemc_con0_before & PMIC_VEMC_EN) ||
        !(g_vemc_con1_before & PMIC_VEMC_QI))
        return -4;
    return 0;
}

/* ufshcd_make_hba_operational(): point the transfer/task lists at kaiho's
 * descriptors and start them. Callers must have stopped the lists first. */
static int ufs_change_pwr_mode(void);

static int ufs_setup_lists(void) {
    uwreg(REG_IE, 0);                             /* polled driver */
    uwreg(REG_UTRIACR, 0);                        /* disable interrupt aggregation */

    uwreg(REG_UTRLBA, (uint32_t)(kva_to_pa(g_utrd) & 0xffffffffu));
    uwreg(REG_UTRLBAU, (uint32_t)(kva_to_pa(g_utrd) >> 32));
    uwreg(REG_UTMRLBA, (uint32_t)(kva_to_pa(g_utmrd) & 0xffffffffu));
    uwreg(REG_UTMRLBAU, (uint32_t)(kva_to_pa(g_utmrd) >> 32));
    __asm__ volatile("dsb sy" ::: "memory");

    g_last_hcs = ureg(REG_HCS);
    uint32_t ready = HCS_UCRDY | HCS_UTRLRDY | HCS_UTMRLRDY;
    if ((g_last_hcs & ready) != ready) {
        dprintf(CRITICAL, "ufs: lists not ready (HCS=0x%x)\n", g_last_hcs);
        return -1;
    }
    uwreg(REG_UTMRLRSR, 1);
    if (ufs_wait_reg(REG_UTMRLRSR, 1, 1, 1) != 0)
        return -2;
    uwreg(REG_UTRLRSR, 1);
    if (ufs_wait_reg(REG_UTRLRSR, 1, 1, 1) != 0)
        return -3;
    return 0;
}

static int ufs_stop_lists(int require_empty_doorbells) {
    uwreg(REG_UTRLRSR, 0);
    if (ufs_wait_reg(REG_UTRLRSR, 1, 0, 1) != 0)
        return -1;
    uwreg(REG_UTMRLRSR, 0);
    if (ufs_wait_reg(REG_UTMRLRSR, 1, 0, 1) != 0)
        return -2;

    if (require_empty_doorbells &&
        (ureg(REG_UTRLDBR) != 0 || ureg(REG_UTMRLDBR) != 0))
        return -3;
    return 0;
}

/* Path A: reuse the running controller. bl2 already brought UFS up (it read
 * this very partition set), so the cheapest fix is to stop both lists, point
 * them at kaiho's descriptors, and restart -- no HCE/Link reset. */
static int ufs_reuse_lists(void) {
    kaiho_status(2, "L ufs: reuse lists");
    if (ufs_stop_lists(1) != 0)
        return -1;
    return ufs_setup_lists();
}

status_t mt_ufs_init(void) {
    g_init_stage = 0;
    g_last_is = 0;
    g_last_uic_rc = 0xff;
    g_last_uic_phase = 0;
    g_last_diag = 0;
    g_last_pwr_rc = 0xff;
    g_pwr_uic_rc = 0xff;
    g_device_reset_assert_rc = -1;
    g_device_reset_deassert_rc = -1;
    g_host_reset_done = 0;
    g_retry_device_reset_count = 0;
    g_link_retry_host_reset_count = 0;
#if KAIHO_UFS_MTK_DEBUG_PROBE
    g_mtk_probe_after_hba_valid = 0;
#endif
#if KAIHO_UFS_PRE_HBA_PEER_PROBE
    g_pre_hba_hcs = 0;
    g_pre_hba_hce = 0;
    g_pre_hba_is = 0;
    g_pre_hba_peer_attempted = 0;
    g_pre_hba_peer_mask = 0xffffffffu;
    g_pre_hba_peer_values[0] = 0xffffffffu;
    g_pre_hba_peer_values[1] = 0xffffffffu;
    g_pre_hba_peer_values[2] = 0xffffffffu;
    g_pre_hba_peer_rc[0] = -127;
    g_pre_hba_peer_rc[1] = -127;
    g_pre_hba_peer_rc[2] = -127;
#endif
    /* Verify platform resources before changing controller state. */
    kaiho_status(2, "L ufs: vcc probe");
    ufs_platform_probe();

#if KAIHO_UFS_STOCK_INIT
    int prereq_rc = ufs_platform_prereqs_ok();
    if (prereq_rc != 0) {
        dprintf(CRITICAL, "ufs: platform prerequisite failed: %d\n", prereq_rc);
        g_init_stage = 1;
        return ERR_NOT_READY;
    }
#endif

#if KAIHO_UFS_PRE_HBA_PEER_PROBE
    g_pre_hba_hcs = ureg(REG_HCS);
    g_pre_hba_hce = ureg(REG_HCE);
    g_pre_hba_is = ureg(REG_IS);
    if ((g_pre_hba_hce & HCE_ENABLE) && (g_pre_hba_hcs & HCS_UCRDY)) {
        g_pre_hba_peer_attempted = 1;
        g_pre_hba_peer_mask =
            ufs_peer_probe(g_pre_hba_peer_values, g_pre_hba_peer_rc);
    }
#endif

#if !KAIHO_UFS_STOCK_INIT
    g_last_is = ureg(REG_IS);
    if (g_last_is & UIC_FATAL_MASK) {
        g_init_stage = 1;
        return ERR_IO;
    }
#endif

    uwreg(REG_IE, 0);
    uwreg(REG_IS, 0xffffffffu);
#if KAIHO_UFS_STOCK_INIT
    /* A failed inherited UTP may leave UTRLDBR set. Cold reset is allowed to
     * clear it, but the list run-stop writes themselves must take effect. */
    if (ufs_stop_lists(0) != 0) {
#else
    /* Reuse must never replace live descriptors or an outstanding request. */
    if (ufs_stop_lists(1) != 0) {
#endif
        g_init_stage = 3;
        return ERR_NOT_READY;
    }

#if KAIHO_UFS_STOCK_INIT
    if (ufs_hba_enable() != 0) {
        g_init_stage = 1;
        return ERR_IO;
    }

#if KAIHO_UFS_MTK_DEBUG_PROBE
    g_mtk_probe_after_hba = ufs_mtk_probe_snapshot(g_mtk_hw_ver);
    g_mtk_probe_after_hba_valid = 1;
#endif

    g_link_rc = ufs_link_startup();
    g_link_hcs = ureg(REG_HCS);
    if (g_link_rc != 0) {
        g_init_stage = 2;
        return ERR_IO;
    }

    /* Clear the expected PA line-reset indication before enabling traffic. */
    (void)ureg(REG_UECPA);
#endif

    g_last_diag = ((g_prelink_fail & 0xffu) << 8) | ((uint32_t)g_link_rc & 0xffu);

    /* Point the lists at kaiho's descriptors before the existing UTP attempt. */
    kaiho_status(2, "L ufs: setup lists");
    if (ufs_setup_lists() != 0 && g_init_stage == 0)
        g_init_stage = 3;

#if KAIHO_UFS_STOCK_INIT
    if (g_init_stage == 0) {
        g_peer_after_link = ufs_peer_probe(NULL, NULL);
        if (g_peer_after_link != 7u) {
            g_init_stage = 2;
            return ERR_NOT_READY;
        }
    }
#endif

    return g_init_stage ? ERR_IO : NO_ERROR;
}

/* Rebuild the controller after a failed transfer. A timeout leaves UTRLDBR set
 * and the request list running, so every later command fails the same way;
 * here the lists are halted, HCE is cycled (which resets the doorbells and the
 * UTRL), LINKSTARTUP runs again and our descriptors are reprogrammed. */
int mt_ufs_recover(void) {
    g_init_stage = 0;
    uwreg(REG_IS, 0xffffffffu);
    (void)ufs_stop_lists(0);

    if (ufs_hba_enable() != 0) {
        g_init_stage = 1;
        return -1;
    }
    g_link_rc = ufs_link_startup();
    g_link_hcs = ureg(REG_HCS);
    if (g_link_rc != 0) {
        g_init_stage = 2;
        return -2;
    }
    (void)ureg(REG_UECPA);

    if (ufs_setup_lists() != 0) {
        g_init_stage = 3;
        return -3;
    }
    g_peer_after_link = ufs_peer_probe(NULL, NULL);
    if (g_peer_after_link != 7u) {
        g_init_stage = 2;
        return -4;
    }
    return 0;
}

/* Build and issue one READ(10) or WRITE(10). data_len must be a multiple of 4.
 * The two differ in exactly three places, so one builder serves both: the UTRD
 * data direction (bits 25-26), the UPIU R/W flag, and the CDB opcode. */
static status_t ufs_data10(uint32_t lun, uint64_t lba, uint32_t nblocks,
                           void *buf, size_t data_len, int write) {
    struct ufs_utrd *utrd = &g_utrd[0];
    struct ufs_ucd *ucd = &g_ucd;
    struct ufs_upiu_req *req = (struct ufs_upiu_req *)ucd->cmd_upiu;

    if (data_len > MAX_PRDT_ENTRY * 128u)
        return ERR_INVALID_ARGS;

    /* --- UTRD DW0 = request_desc_header (little-endian bitfield):
     *   interrupt = bit24, data_direction = bits25-26, command_type = bits28-31.
     * command_type MUST be UTP_CMD_TYPE_UFS_STORAGE = 1 here (NOT the UPIU
     * command_set_type, which is SCSI=0). Linux sets
     * lrbp->command_type = UTP_CMD_TYPE_UFS_STORAGE for storage commands and
     * U-Boot uses (0x1 << 28); using 0 makes the controller reject every
     * transfer with OCS_FATAL_ERROR and no response UPIU. --- */
    utrd->dw0 = ((write ? 1u : 2u) << 25) | (1u << 28) | (1u << 24);
    utrd->dw1 = 0;
    utrd->dw2 = 0xf;    /* OCS = invalid */
    utrd->dw3 = 0;
    uint64_t ucd_pa = kva_to_pa(ucd);
    utrd->ucd_lo = (uint32_t)ucd_pa;
    utrd->ucd_hi = (uint32_t)(ucd_pa >> 32);
    utrd->rsp_upiu_len = UCD_SIZE >> 2;
    utrd->rsp_upiu_off = UCD_SIZE >> 2;
    utrd->prdt_off = (2 * UCD_SIZE) >> 2;

    /* --- PRDT --- */
    size_t remain = data_len;
    uint8_t *p = (uint8_t *)buf;
    uint32_t nprd = 0;
    while (remain && nprd < 128) {
        size_t chunk = remain > MAX_PRDT_ENTRY ? MAX_PRDT_ENTRY : remain;
        uint64_t pa = kva_to_pa(p);
        ucd->prd[nprd].base_lo = (uint32_t)pa;
        ucd->prd[nprd].base_hi = (uint32_t)(pa >> 32);
        ucd->prd[nprd].reserved = 0;
        /* UFSHCI Data Byte Count is 0-based (size = bytes - 1). */
        ucd->prd[nprd].size = (uint32_t)(chunk - 1);
        p += chunk;
        remain -= chunk;
        nprd++;
    }
    utrd->prdt_len = (uint16_t)nprd;

    /* --- Command UPIU --- */
    memset(req, 0, sizeof(*req));
    req->hdr_dw0 = UPIU_HEADER_DWORD(UPIU_TRANSACTION_COMMAND,
                                     write ? UPIU_CMD_FLAGS_WRITE : UPIU_CMD_FLAGS_READ,
                                     lun & 0xff, 0 /* task tag */);
    req->hdr_dw1 = UPIU_HEADER_DWORD(0 /* SCSI command set */, 0, 0, 0);
    req->hdr_dw2 = 0;
    req->exp_data_len = __builtin_bswap32((uint32_t)data_len);
    /* CDB: READ(10) = 0x28, WRITE(10) = 0x2a */
    req->cdb[0] = write ? 0x2a : 0x28;
    req->cdb[2] = (uint8_t)(lba >> 24);
    req->cdb[3] = (uint8_t)(lba >> 16);
    req->cdb[4] = (uint8_t)(lba >> 8);
    req->cdb[5] = (uint8_t)(lba);
    req->cdb[7] = (uint8_t)(nblocks >> 8);
    req->cdb[8] = (uint8_t)(nblocks);

    memset(ucd->rsp_upiu, 0, UCD_SIZE);

    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)utrd, sizeof(*utrd));
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)ucd, sizeof(*ucd));
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)buf, data_len);
    __asm__ volatile("dsb sy" ::: "memory");

    uwreg(REG_IS, 0xffffffffu);   /* clear stale status */
    uwreg(REG_UTRLDBR, 1);        /* ring doorbell slot 0 */

    int done = 0;
    for (uint32_t i = 0; i < 200000; i++) {   /* bounded ~2 s */
        uint32_t is = ureg(REG_IS);
        if (is) {
            uwreg(REG_IS, is);
            g_last_is = is;
            if (is & UIC_ERROR_MASK) {
                /* A UIC error aborts the transfer with the doorbell still set;
                 * stop the list so the next command is not queued behind it. */
                g_last_dbr = ureg(REG_UTRLDBR);
                uwreg(REG_IS, 0xffffffffu);
                (void)ufs_stop_lists(0);
                return ERR_IO;
            }
            if (is & IS_UTP_TRANSFER_REQ_COMPL) {
                done = 1;
                break;
            }
        }
        ufs_udelay(10);
    }
    if (!done) {
        g_last_dbr = ureg(REG_UTRLDBR);
        g_last_hcs = ureg(REG_HCS);
        dprintf(CRITICAL, "ufs: %s timeout (IS=0x%08x DBR=0x%08x HCS=0x%08x)\n",
                write ? "write" : "read", ureg(REG_IS), g_last_dbr, g_last_hcs);
        /* Retire the outstanding request: clear its status and halt the list so
         * the next READ(10) is not queued behind a request that never finishes.
         * mt_ufs_recover() rebuilds the controller from HCE afterwards. */
        uwreg(REG_IS, 0xffffffffu);
        (void)ufs_stop_lists(0);
        return ERR_TIMED_OUT;
    }

    __asm__ volatile("dsb sy" ::: "memory");
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)utrd, sizeof(*utrd));
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)ucd, sizeof(*ucd));
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)buf, data_len);

    g_last_ocs = utrd->dw2 & 0xf;
    g_last_rsp = ucd->rsp_upiu[0];
    if (g_last_ocs != OCS_SUCCESS) {
        dprintf(CRITICAL, "ufs: %s OCS=0x%x rsp=0x%02x (lba=0x%llx n=%u)\n",
                write ? "write" : "read",
                g_last_ocs, g_last_rsp, (unsigned long long)lba, nblocks);
        return ERR_IO;
    }
    return NO_ERROR;
}

/* Issue a zero-data SCSI command (no PRDT) to a LUN and return its sub-OCS
 * (0xff on timeout). Used for TEST UNIT READY (0x00) as a diagnostic and for
 * SYNCHRONIZE CACHE(10) (0x35) to force the device's write cache to NAND. */
static uint32_t ufs_nodata(uint32_t lun, uint8_t cdb0) {
    struct ufs_utrd *utrd = &g_utrd[0];
    struct ufs_ucd *ucd = &g_ucd;
    struct ufs_upiu_req *req = (struct ufs_upiu_req *)ucd->cmd_upiu;

    utrd->dw0 = (0u << 25) | (1u << 28) | (1u << 24);   /* no data, UFS storage cmd, intr */
    utrd->dw1 = 0;
    utrd->dw2 = 0xf;
    utrd->dw3 = 0;
    utrd->ucd_lo = (uint32_t)(kva_to_pa(ucd) & 0xffffffffu);
    utrd->ucd_hi = (uint32_t)(kva_to_pa(ucd) >> 32);
    utrd->rsp_upiu_len = UCD_SIZE >> 2;
    utrd->rsp_upiu_off = UCD_SIZE >> 2;
    utrd->prdt_len = 0;
    utrd->prdt_off = (2 * UCD_SIZE) >> 2;

    memset(req, 0, sizeof(*req));
    req->hdr_dw0 = UPIU_HEADER_DWORD(UPIU_TRANSACTION_COMMAND, 0 /* no data */,
                                     lun & 0xff, 0);
    req->hdr_dw1 = UPIU_HEADER_DWORD(0, 0, 0, 0);
    req->hdr_dw2 = 0;
    req->exp_data_len = 0;
    req->cdb[0] = cdb0;
    memset(ucd->rsp_upiu, 0, UCD_SIZE);

    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)utrd, sizeof(*utrd));
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)ucd, sizeof(*ucd));
    __asm__ volatile("dsb sy" ::: "memory");

    uwreg(REG_IS, 0xffffffffu);
    uwreg(REG_UTRLDBR, 1);

    int done = 0;
    for (uint32_t i = 0; i < 100000; i++) {
        uint32_t is = ureg(REG_IS);
        if (is) {
            uwreg(REG_IS, is);
            if (is & IS_UTP_TRANSFER_REQ_COMPL) { done = 1; break; }
        }
        ufs_udelay(10);
    }

    __asm__ volatile("dsb sy" ::: "memory");
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)utrd, sizeof(*utrd));
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)ucd, sizeof(*ucd));

    g_last_tur_ocs = done ? (utrd->dw2 & 0xf) : 0xff;
    g_last_tur_rsp = ucd->rsp_upiu[0];
    dprintf(CRITICAL, "ufs: cmd %02x done=%d ocs=0x%x rsp=0x%02x\n",
            cdb0, done, g_last_tur_ocs, g_last_tur_rsp);
    return g_last_tur_ocs;
}

/* Diagnostic: zero-data TEST UNIT READY, i.e. exercise the command/UPIU path
 * with no PRDT and no data transfer. Separates a broken command path from a
 * broken data path. Returns sub-OCS (or 0xff on timeout). */
uint32_t mt_ufs_testcmd(uint32_t lun) {
    return ufs_nodata(lun, 0x00);
}

/* Flush the device's volatile write cache. Without this a WRITE(10) can sit in
 * the UFS device's cache and be lost when the SoC resets straight out of the
 * handoff, which is exactly when the crash log has to survive. */
status_t mt_ufs_sync_cache(uint32_t lun) {
    uint32_t ocs = ufs_nodata(lun, 0x35);   /* SYNCHRONIZE CACHE(10), whole device */
    return ocs == OCS_SUCCESS ? NO_ERROR : ERR_IO;
}

/* MTK ufs_mtk_pre_pwr_change() + ufshcd_change_power_mode() to HS-G3, recovered
 * from bl2_ext.bin's ufshcd_change_power_mode (0x220d4..0x2243c). This is the
 * exact sequence stock bl2/LK run (expdb.log: "info: RX HS-G3, setting is 3" /
 * "info: TX HS-G3, setting is 3"). Device testing showed this sequence is
 * accepted but inert on the inherited controller state, so it is retained only
 * as a reference. The no-HCE recovery build does not call it. */
static int ufs_change_pwr_mode(void) {
    uint32_t lane_rx = 0, lane_tx = 0;
    dme_get(PA_CONNECTEDRXDATALANES, 0, &lane_rx);
    dme_get(PA_CONNECTEDTXDATALANES, 0, &lane_tx);
    if (lane_rx == 0) lane_rx = 1;
    if (lane_tx == 0) lane_tx = 1;

    kaiho_status(2, "L ufs: pwr mode HS-G3");

    /* --- vendor pre-writes (ufs_mtk_pre_pwr_change) --- */
    dme_set(PA_TXHSADAPTTYPE, 0, PA_ADAPT);
    dme_set(PA_PWRMODEUSERDATA0, 0, 0x1fff);
    dme_set(PA_PWRMODEUSERDATA3, 0, 0x1fff);
    dme_set(PA_PWRMODEUSERDATA4, 0, 0xffff);
    dme_set(PA_PWRMODEUSERDATA5, 0, 0x7fff);

    /* trailing clocks: peer min-RX -> local TX, local min-RX -> peer TX */
    uint32_t tc = 0;
    if (dme_peer_get(PA_MINRXTRAILINGCLOCKS, 0, &tc) == 0)
        dme_set(PA_TXTRAILINGCLOCKS, 0, tc);
    if (dme_get(PA_MINRXTRAILINGCLOCKS, 0, &tc) == 0)
        dme_peer_set(PA_TXTRAILINGCLOCKS, 0, tc);

    /* --- PA-layer attributes, in the vendor order --- */
    int r0 = dme_set(PA_TXTERMINATION, 0, 1);
    dme_set(PA_RXTERMINATION, 0, 1);
    dme_set(PA_TXGEAR, 0, UFS_HS_G3);
    dme_set(PA_RXGEAR, 0, UFS_HS_G3);
    dme_set(PA_ACTIVETXDATALANES, 0, lane_tx);
    dme_set(PA_ACTIVERXDATALANES, 0, lane_rx);
    dme_set(PA_HSSERIES, 0, PA_HS_MODE_B);

    int r = uic_send(UIC_CMD_DME_SET, UIC_ARG_MIB(PA_PWRMODE), 0,
                     (PWR_FAST_MODE << 4) | PWR_FAST_MODE);
    g_pwr_uic_rc = g_last_uic_rc;
    g_last_pwr_rc = ((uint32_t)(r0 & 0xf) << 4) | (uint32_t)(r & 0xf);

    for (uint32_t i = 0; i < 2000; i++) {
        if ((ureg(REG_HCS) & HCS_UPMCRS_MASK) == UPMCRS_PWR_LOCAL)
            break;
        ufs_udelay(100);
    }
    dprintf(CRITICAL, "ufs: pwr change r0=%d rc=%d uic=%u HCS=0x%x lanes rx=%u tx=%u\n",
            r0, r, (unsigned)g_pwr_uic_rc, ureg(REG_HCS), lane_rx, lane_tx);
    return r;
}

/* Put the link back into PWM-G1 slow mode once LK is done reading.
 *
 * The reads are finished by then, so slow mode costs nothing here, and it hands
 * the kernel the link state its own ufs-mtk driver expects at probe instead of a
 * live HS-G3 link with LK's PA settings still applied. */
static int ufs_pwr_slow(void) {
    uint32_t lane_rx = 0, lane_tx = 0;
    dme_get(PA_CONNECTEDRXDATALANES, 0, &lane_rx);
    dme_get(PA_CONNECTEDTXDATALANES, 0, &lane_tx);
    if (lane_rx == 0) lane_rx = 1;
    if (lane_tx == 0) lane_tx = 1;

    dme_set(PA_TXGEAR, 0, UFS_PWM_G1);
    dme_set(PA_RXGEAR, 0, UFS_PWM_G1);
    dme_set(PA_TXTERMINATION, 0, 0);
    dme_set(PA_RXTERMINATION, 0, 0);
    dme_set(PA_ACTIVETXDATALANES, 0, lane_tx);
    dme_set(PA_ACTIVERXDATALANES, 0, lane_rx);

    int r = uic_send(UIC_CMD_DME_SET, UIC_ARG_MIB(PA_PWRMODE), 0,
                     (PWR_SLOW_MODE << 4) | PWR_SLOW_MODE);
    g_pwr_uic_rc = g_last_uic_rc;
    for (uint32_t i = 0; i < 2000; i++) {
        if ((ureg(REG_HCS) & HCS_UPMCRS_MASK) == UPMCRS_PWR_LOCAL)
            break;
        ufs_udelay(100);
    }
    dprintf(CRITICAL, "ufs: pwr slow rc=%d uic=%u HCS=0x%x\n", r,
            (unsigned)g_pwr_uic_rc, ureg(REG_HCS));
    return r;
}

/* ---- link speed probe ------------------------------------------------------
 * A PWM (slow-mode) link moves a fraction of a MB/s no matter how large the
 * command is; HS-G3 moves hundreds of MB/s. Timing one 256 KiB read before and
 * after ufs_change_pwr_mode() therefore says both whether the power-mode change
 * took effect and what it is worth, without trusting the DME readback alone. */
#define PWR_PROBE_BLOCKS 64u                      /* 256 KiB */
#define PWR_PROBE_LBA    0x8000ull                /* 32 MiB, inside LUN 0 */
static uint8_t g_pwr_probe_buf[PWR_PROBE_BLOCKS * 4096u]
    __attribute__((aligned(4096)));

static uint32_t pwr_probe_kbs(uint64_t lba) {
    uint64_t t0 = ufs_cnt();
    status_t st = ufs_data10(0, lba, PWR_PROBE_BLOCKS, g_pwr_probe_buf,
                             sizeof(g_pwr_probe_buf), 0);
    uint64_t us = ((ufs_cnt() - t0) * 1000000u) / ufs_cnt_hz();
    if (st != NO_ERROR || us == 0)
        return 0;
    return (uint32_t)((uint64_t)sizeof(g_pwr_probe_buf) * 1000u / us);
}

static void pwr_probe_row(uint32_t row, const char *tag, uint32_t kbs) {
    uint32_t pwr = 0, txg = 0, rxg = 0, ppwr = 0xffffffffu;
    char line[56];
    dme_get(PA_PWRMODE, 0, &pwr);
    dme_get(PA_TXGEAR, 0, &txg);
    dme_get(PA_RXGEAR, 0, &rxg);
    (void)dme_peer_get(PA_PWRMODE, 0, &ppwr);
    snprintf(line, sizeof(line), "L %s p=%x g=%x/%x q=%x %uK", tag, pwr, txg, rxg,
             ppwr, kbs);
    kaiho_status(row, line);
}

void mt_ufs_pwr_probe(void) {
    uint32_t before = pwr_probe_kbs(PWR_PROBE_LBA);
    pwr_probe_row(12, "pwrb", before);

    int rc = ufs_change_pwr_mode();
    uint32_t after = pwr_probe_kbs(PWR_PROBE_LBA);

    /* A power change that breaks the link would cost the whole boot; rebuild the
     * controller (which brings it up in slow mode again) and re-probe once. */
    uint32_t retry = 0;
    if (after < before / 2u) {
        int rrc = mt_ufs_recover();
        retry = rrc == 0 ? pwr_probe_kbs(PWR_PROBE_LBA) : 0;
        if (retry > after) {
            after = retry;
            pwr_probe_row(12, "pwrr", retry);
        }
    }
    pwr_probe_row(13, "pwra", after);
    dprintf(CRITICAL, "ufs: pwr probe before=%u KB/s after=%u KB/s retry=%u rc=%d\n",
            before, after, retry, rc);
}

void mt_ufs_link_restore(void) {
    ufs_pwr_slow();
    pwr_probe_row(14, "pwrrst", pwr_probe_kbs(PWR_PROBE_LBA));
}

void mt_ufs_init_dump(void) {
#if KAIHO_UFS_MTK_DEBUG_PROBE
    g_mtk_probe_after_valid = 0;
    if (g_mtk_probe_before_valid &&
        !(DRV_Reg32(TOPCKGEN_BASE + TOP_CLK_CFG_12) & TOP_UFS_PARENT_MASK) &&
        !(DRV_Reg32(INFRACFG_AO_BASE + INFRA_IFRAO2_STA) & INFRA_UFS_GATE_MASK)) {
        g_mtk_probe_after = ufs_mtk_probe_snapshot(g_mtk_hw_ver);
        g_mtk_probe_after_valid = 1;
    }
#endif
    uint32_t hcs = ureg(REG_HCS);
    uint32_t hce = ureg(REG_HCE);
    uint32_t is = ureg(REG_IS);
    uint32_t uecpa = ureg(REG_UECPA);
    uint32_t uecdl = ureg(REG_UECDL);
    char line[56];

    snprintf(line, sizeof(line), "L init st=%u hcs=%x hce=%x",
             g_init_stage, hcs, hce);
    kaiho_status(4, line);
    snprintf(line, sizeof(line), "L init is=%x pa=%x dl=%x", is, uecpa, uecdl);
    kaiho_status(5, line);
#if KAIHO_UFS_STOCK_PRELINK || KAIHO_UFS_VENDOR_PRELINK
    snprintf(line, sizeof(line), "L init pre=s%u v%u f=%x rc=%d link=%d",
             KAIHO_UFS_STOCK_PRELINK, KAIHO_UFS_VENDOR_PRELINK,
             g_prelink_fail, g_prelink_first_rc, g_link_rc);
#else
    snprintf(line, sizeof(line), "L init pre=skip link=%d", g_link_rc);
#endif
    kaiho_status(6, line);
#if KAIHO_UFS_RESET_DEVICE_ON_RETRY
    snprintf(line, sizeof(line), "L init smc=%lld/%lld retry=%u rh=%u host=%s",
             (long long)g_device_reset_assert_rc,
             (long long)g_device_reset_deassert_rc,
             g_retry_device_reset_count,
             g_link_retry_host_reset_count,
             g_host_reset_done ? "done" : "skip");
#else
    snprintf(line, sizeof(line), "L init smc=%lld/%lld host=%s",
             (long long)g_device_reset_assert_rc,
             (long long)g_device_reset_deassert_rc,
             g_host_reset_done ? "done" : "skip");
#endif
    kaiho_status(7, line);
    snprintf(line, sizeof(line), "L pre reset=skip (stock LK)");
    kaiho_status(10, line);
    snprintf(line, sizeof(line), "L uic p=%u is=%x rc=%x",
             g_last_uic_phase, g_last_is, g_last_uic_rc);
    kaiho_status(11, line);
    if (g_uic_err_valid) {
        snprintf(line, sizeof(line), "L UIC cmd=%x arg1=%x",
                 g_uic_err_cmd, g_uic_err_arg1);
        kaiho_status(12, line);
        snprintf(line, sizeof(line), "L UIC arg2=%x arg3=%x",
                 g_uic_err_arg2, g_uic_err_arg3);
        kaiho_status(13, line);
        snprintf(line, sizeof(line), "L UIC HCS=%x", g_uic_err_hcs);
        kaiho_status(14, line);
        if (g_uic_uec_valid) {
            snprintf(line, sizeof(line), "L END PA=%x DL=%x",
                     g_uic_err_uecpa, g_uic_err_uecdl);
            kaiho_status(15, line);
            snprintf(line, sizeof(line), "L END N=%x T=%x DME=%x",
                     g_uic_err_uecn, g_uic_err_uect, g_uic_err_uecdme);
            kaiho_status(16, line);
        } else {
            kaiho_status(15, "L END UEC snapshot unavailable");
        }
    } else {
        kaiho_status(12, "L UIC error snapshot unavailable");
    }
    snprintf(line, sizeof(line), "L init clk=%x/%x ref=%x",
             g_topclk_before, g_infraclk_before, g_refclk_state);
    kaiho_status(8, line);
    snprintf(line, sizeof(line), "L init vcc=%x/%x rc=%d peer=%x",
             g_vemc_con0_before, g_vemc_con1_before, g_vcc_rc,
             g_peer_after_link);
    kaiho_status(9, line);
#if KAIHO_UFS_MTK_DEBUG_PROBE
    if (g_mtk_probe_before_valid && g_mtk_probe_after_hba_valid &&
        g_mtk_probe_after_valid) {
        snprintf(line, sizeof(line), "L UFS p=%08x>%08x>%08x",
                 g_mtk_probe_before, g_mtk_probe_after_hba, g_mtk_probe_after);
        kaiho_status(17, line);
    } else {
        kaiho_status(17, "L UFS probe unavailable");
    }
#endif
#if KAIHO_UFS_PRE_HBA_PEER_PROBE
    if (g_pre_hba_peer_attempted) {
        snprintf(line, sizeof(line), "L pre-peer h=%x/%x is=%x m=%x",
                 g_pre_hba_hcs, g_pre_hba_hce, g_pre_hba_is,
                 g_pre_hba_peer_mask);
        kaiho_status(18, line);
        snprintf(line, sizeof(line), "L pre-peer rc=%d/%d/%d",
                 g_pre_hba_peer_rc[0], g_pre_hba_peer_rc[1],
                 g_pre_hba_peer_rc[2]);
        kaiho_status(19, line);
        snprintf(line, sizeof(line), "L peer val=%x/%x/%x",
                 g_pre_hba_peer_values[0], g_pre_hba_peer_values[1],
                 g_pre_hba_peer_values[2]);
        kaiho_status(20, line);
    } else {
        snprintf(line, sizeof(line), "L pre-peer skip h=%x/%x is=%x",
                 g_pre_hba_hcs, g_pre_hba_hce, g_pre_hba_is);
        kaiho_status(18, line);
        kaiho_status(19, "L pre-peer rc=skip");
        kaiho_status(20, "L peer val=skip");
    }
#endif
    /* LINKSTARTUP wait-window trace: first non-zero IS and the HCS at that
     * instant, every IS bit seen, the first PA error, and whether a UIC
     * completion ever arrived (and its result code). */
    snprintf(line, sizeof(line), "L ls f=%x h=%x t=%u",
             g_ls_first_is, g_ls_first_hcs, g_ls_first_us / 1000u);
    kaiho_status(21, line);
    snprintf(line, sizeof(line), "L ls seen=%x e=%x t=%u",
             g_ls_seen_is, g_ls_err_is, g_ls_err_us / 1000u);
    kaiho_status(22, line);
    if (g_ls_compl_us != 0xffffffffu) {
        snprintf(line, sizeof(line), "L ls c=%u rc=%x",
                 g_ls_compl_us / 1000u, g_ls_rc);
        kaiho_status(23, line);
    } else {
        kaiho_status(23, "L ls c=none");
    }
}

/* Dump the UniPro link state + UIC error codes on screen (diagnostic).
 *
 * Important: DME_GET reads a *local* (host) UniPro attribute, so everything
 * kaiho has measured so far (PA_PWRMODE/TXGEAR/RXGEAR, lane counts) describes
 * only the host side and says nothing about whether the device is reachable.
 * A UTP transfer failing with no response UPIU while the host looks healthy is
 * therefore ambiguous between "host PA config wrong" and "device/link not
 * actually up". DME_PEER_GET reads the *device's* attributes, which resolves
 * that: if the peer reads fail or disagree with the host, the link is the
 * problem, not the host PA configuration. Snapshot the failure registers
 * before issuing any diagnostic UIC command so a peer-read failure cannot
 * destroy or replace the original UTP evidence. */
void mt_ufs_link_dump(void) {
    uint32_t snap_hcs = ureg(REG_HCS);
    uint32_t snap_is = g_last_is ? g_last_is : ureg(REG_IS);
    uint32_t snap_uecpa = ureg(REG_UECPA);
    uint32_t snap_uecdl = ureg(REG_UECDL);
    uint32_t snap_uecn = ureg(REG_UECN);
    uint32_t snap_uect = ureg(REG_UECT);
    uint32_t snap_uecdme = ureg(REG_UECDME);
    uint32_t snap_dbr = ureg(REG_UTRLDBR);
    uint32_t snap_rsr = ureg(REG_UTRLRSR);

    uint32_t pwr = 0, txg = 0, rxg = 0, ctx = 0, crx = 0, atx = 0, lcc = 0, scr = 0;
    int rl1 = dme_get(PA_PWRMODE, 0, &pwr);
    int rl2 = dme_get(PA_TXGEAR, 0, &txg);
    int rl3 = dme_get(PA_RXGEAR, 0, &rxg);
    uint32_t lok = (uint32_t)((rl1 == 0) << 2) | (uint32_t)((rl2 == 0) << 1) |
                   (uint32_t)(rl3 == 0);
    dme_get(PA_CONNECTEDTXDATALANES, 0, &ctx);
    dme_get(PA_CONNECTEDRXDATALANES, 0, &crx);
    dme_get(PA_ACTIVETXDATALANES, 0, &atx);
    dme_get(PA_LOCAL_TX_LCC_ENABLE, 0, &lcc);
    dme_get(PA_SCRAMBLING, 0, &scr);

    /* Device (peer) view of the same link attributes. */
    uint32_t ppwr = 0xffffffffu, ptxg = 0xffffffffu, prxg = 0xffffffffu;
    int rp1 = dme_peer_get(PA_PWRMODE, 0, &ppwr);
    int rp2 = dme_peer_get(PA_TXGEAR, 0, &ptxg);
    int rp3 = dme_peer_get(PA_RXGEAR, 0, &prxg);
    uint32_t pok = (uint32_t)((rp1 == 0) << 2) | (uint32_t)((rp2 == 0) << 1) |
                   (uint32_t)(rp3 == 0);
    uint32_t cross = 0;
    if (lok == 7 && pok == 7) {
        uint32_t gear_match = (txg == prxg) && (rxg == ptxg);
        uint32_t pwr_match = ((pwr & 0xf) == ((ppwr >> 4) & 0xf)) &&
                             (((pwr >> 4) & 0xf) == (ppwr & 0xf));
        cross = (gear_match ? 2u : 0u) | (pwr_match ? 1u : 0u);
    }

    dprintf(CRITICAL,
            "ufs: pwr=%x txg=%x rxg=%x ctx=%x crx=%x atx=%x lcc=%x scr=%x "
            "peer pwr=%x txg=%x rxg=%x lok=%x pok=%x cross=%x "
            "lrc=%d/%d/%d prc=%d/%d/%d\n",
            pwr, txg, rxg, ctx, crx, atx, lcc, scr, ppwr, ptxg, prxg, lok,
            pok, cross, rl1, rl2, rl3, rp1, rp2, rp3);

    char line[56];
    snprintf(line, sizeof(line), "L lnk pwr=%x txg=%x rxg=%x lok=%x",
             pwr, txg, rxg, lok);
    kaiho_status(6, line);
    snprintf(line, sizeof(line), "L lnk ctx=%x crx=%x atx=%x", ctx, crx, atx);
    kaiho_status(7, line);
    snprintf(line, sizeof(line), "L peer pwr=%x txg=%x rxg=%x pok=%x",
             ppwr, ptxg, prxg, pok);
    kaiho_status(8, line);
    snprintf(line, sizeof(line), "L peer rc=%d/%d/%d cross=%x",
             rp1, rp2, rp3, cross);
    kaiho_status(9, line);

    snprintf(line, sizeof(line), "L hcs=%x is=%x uecpa=%x",
             snap_hcs, snap_is, snap_uecpa);
    kaiho_status(10, line);
    snprintf(line, sizeof(line), "L err uecdl=%x uecn=%x uect=%x",
             snap_uecdl, snap_uecn, snap_uect);
    kaiho_status(11, line);
    snprintf(line, sizeof(line), "L err dme=%x dbr=%x rsr=%x",
             snap_uecdme, snap_dbr, snap_rsr);
    kaiho_status(12, line);
    snprintf(line, sizeof(line), "L clk top=%x>%x",
             g_topclk_before, g_topclk_after);
    kaiho_status(13, line);
    snprintf(line, sizeof(line), "L clk ifr=%x>%x ref=%x",
             g_infraclk_before, g_infraclk_after, g_refclk_state);
    kaiho_status(14, line);
    snprintf(line, sizeof(line), "L vcc con0=%x>%x con1=%x>%x",
             g_vemc_con0_before, g_vemc_con0_after,
             g_vemc_con1_before, g_vemc_con1_after);
    kaiho_status(15, line);
    snprintf(line, sizeof(line), "L vcc init=%x rc=%d peer=%x/%x/%x/%x",
             g_pwrap_init, g_vcc_rc, g_peer_before_clk, g_peer_after_clk,
             g_peer_after_vcc, g_peer_after_link);
    kaiho_status(16, line);
    snprintf(line, sizeof(line), "L link pre=%x/%d rc=%d hcs=%x",
             g_prelink_fail, g_prelink_first_rc, g_link_rc, g_link_hcs);
    kaiho_status(17, line);
    snprintf(line, sizeof(line), "L rst smc=%lld/%lld host=off",
             (long long)g_device_reset_assert_rc,
             (long long)g_device_reset_deassert_rc);
    kaiho_status(18, line);
}

/* Timing of the last mt_ufs_read(), for the on-screen boot rows. */
static uint64_t g_read_us;
static uint32_t g_read_cmds;

uint64_t mt_ufs_last_read_us(void) {
    return g_read_us;
}

uint32_t mt_ufs_last_read_cmds(void) {
    return g_read_cmds;
}

/* One READ(10) per 1 MiB (8 PRDT entries of 128 KiB). The earlier 32-block
 * (128 KiB) chunk cost a full command round trip per 32 blocks, which measured
 * as ~0.5 MB/s on this device; batching 8x more data per command removes
 * seven of every eight round trips. */
#ifndef KAIHO_UFS_CHUNK_BLOCKS
#define KAIHO_UFS_CHUNK_BLOCKS 256u
#endif

status_t mt_ufs_read_blocks(uint32_t lun, uint64_t lba, uint32_t nblocks, void *buf,
                            uint32_t chunk_blocks) {
    uint8_t *p = (uint8_t *)buf;
    uint32_t remaining = nblocks;
    int recovered = 0;
    uint64_t t0 = ufs_cnt();
    uint32_t cmds = 0;
    if (!chunk_blocks)
        chunk_blocks = KAIHO_UFS_CHUNK_BLOCKS;
    status_t st = NO_ERROR;
    while (remaining) {
        uint32_t n = remaining > chunk_blocks ? chunk_blocks : remaining;
        status_t err = ufs_data10(lun, lba, n, p, (size_t)n * 4096u, 0);
        cmds++;
        if (err != NO_ERROR) {
            if (recovered) {
                st = err;
                break;
            }
            /* One controller rebuild is cheap compared to losing the boot. */
            recovered = 1;
            kaiho_status(2, "L ufs: recover after read");
            if (mt_ufs_recover() != 0) {
                st = err;
                break;
            }
            continue;
        }
        lba += n;
        p += (size_t)n * 4096u;
        remaining -= n;
    }
    g_read_us = ((ufs_cnt() - t0) * 1000000u) / ufs_cnt_hz();
    g_read_cmds = cmds;
    return st;
}

status_t mt_ufs_read(uint32_t lun, uint64_t lba, uint32_t nblocks, void *buf) {
    return mt_ufs_read_blocks(lun, lba, nblocks, buf, KAIHO_UFS_CHUNK_BLOCKS);
}

/* Write nblocks 4 KiB blocks at lba. buf must be 4 KiB aligned and physically
 * contiguous (a static buffer), since the PRDT points at its physical address.
 * Issues one WRITE(10) per chunk_blocks; no cache flush — the caller decides
 * whether the data has to survive a reset (see mt_ufs_sync_cache). */
status_t mt_ufs_write_blocks(uint32_t lun, uint64_t lba, uint32_t nblocks, void *buf,
                             uint32_t chunk_blocks) {
    if (!chunk_blocks)
        chunk_blocks = KAIHO_UFS_CHUNK_BLOCKS;
    uint8_t *p = buf;
    status_t st = NO_ERROR;
    while (nblocks) {
        uint32_t n = nblocks > chunk_blocks ? chunk_blocks : nblocks;
        if ((size_t)n * 4096u > MAX_PRDT_ENTRY * 128u)
            n = (MAX_PRDT_ENTRY * 128u) / 4096u;
        status_t err = ufs_data10(lun, lba, n, p, (size_t)n * 4096u, 1);
        if (err != NO_ERROR)
            return err;
        st = err;
        lba += n;
        nblocks -= n;
        p += (size_t)n * 4096u;
    }
    return st;
}

status_t mt_ufs_read_bytes(uint32_t lun, uint64_t byte_off, size_t nbytes, void *buf) {
    const uint32_t bsz = 4096;
    uint64_t lba = byte_off / bsz;
    uint32_t skip = (uint32_t)(byte_off % bsz);
    size_t total = skip + nbytes;
    uint32_t nblocks = (uint32_t)((total + bsz - 1) / bsz);

    if (skip == 0 && (nbytes % bsz) == 0)
        return mt_ufs_read(lun, lba, nblocks, buf);

    uint8_t *tmp = mt_ufs_bounce(nblocks);
    if (!tmp)
        return ERR_NO_MEMORY;
    status_t err = mt_ufs_read(lun, lba, nblocks, tmp);
    if (err == NO_ERROR)
        memcpy(buf, tmp + skip, nbytes);
    return err;
}
