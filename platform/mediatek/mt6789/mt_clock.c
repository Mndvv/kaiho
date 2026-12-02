/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * PERICFG clock helper — T2.3a stub.
 *
 * Preloader leaves DRAM + most PERICFG clocks up. This stub only ungates
 * candidate bits and validates that the register interface is alive via
 * fastboot boot. No PMIC/topckgen sequencing yet — deferred to T2.3b
 * after RAM-only probe on device shows which bits actually gate MSDC/
 * UFS. EMI 0x10203000 is pass-through (no gate) — just mapped.
 */
#include <lk/debug.h>
#include <lk/reg.h>
#include <platform/mt_typedefs.h>
#include <platform/mt_reg_base.h>
#include <platform/mt_clock.h>

void mt_pericfg_enable_clock(uint32_t reg_offset, uint32_t bit) {
    uint32_t base = PERICFG_BASE + reg_offset;
    /* PDN is active-high: clear bit to ungate. Use CLRREG path. */
    DRV_ClrReg32((unsigned int)base, 1u << bit);
    dprintf(SPEW, "mt_clock: PERICFG+0x%x bit %u ungated (reg 0x%x = 0x%x)\n",
            reg_offset, bit, base, DRV_Reg32((unsigned int)base));
}

void mt_pericfg_disable_clock(uint32_t reg_offset, uint32_t bit) {
    uint32_t base = PERICFG_BASE + reg_offset;
    DRV_SetReg32((unsigned int)base, 1u << bit);
}

void mt_clock_init(void) {
    /* GPT gate already handled by mt_gpt.c gpt_power_on() (PDN0 bit13).
     * Probe that PERICFG is mapped and log PDN states for bring-up.
     */
    uint32_t pdn0 = DRV_Reg32(PERICFG_BASE + 0x10);
    uint32_t pdn1 = DRV_Reg32(PERICFG_BASE + 0x14);
    dprintf(INFO, "mt_clock: pericfg PDN0=0x%08x PDN1=0x%08x (bit13 GPT gate)\n", pdn0, pdn1);
}

void mt_msdc_clock_enable(unsigned int msdc_id) {
    /*
     * DTB clocks for mt6789-mmc (11230000):
     *   clocks = topckgen phandles → source/bus_clk/crypto etc
     *   real driver would parse DTB clock-cells + program TOPCKGEN
     *   mux/div. Stub: ungate broad PERICFG bits and TOPCKGEN bit 13-like
     *   pattern, then log. MSDC0 (eMMC) vs MSDC1 (SD) vs MSDC2/3 (SDIO)
     *   may share gates — use conservative ungate of PDN0 low bits.
     *
     * This is intentionally permissive: preloader already ungated.
     * Real sequencing added after device probe confirms which bit
     * actually controls MSDC via fastboot boot logging of before/after.
     */
    dprintf(INFO, "mt_msdc_clock_enable: msdc%u stub (PERICFG 0x10003000, TOPCKGEN 0x10000000)\n", msdc_id);
    /* Ungate candidate PDN0 bits 0..7 and PDN1 bits 0..3 — broad but
     * matches mt8173/mt6797 pattern where MSDC lives in low PDN bits.
     * Safe because these bits are already 0 on healthy boot; write is
     * idempotent if already ungated.
     */
    for (uint32_t b = 0; b < 4; b++) {
        mt_pericfg_enable_clock(0x10, b);
    }
    (void)msdc_id;
}

void mt_msdc_clock_disable(unsigned int msdc_id) {
    dprintf(SPEW, "mt_msdc_clock_disable: msdc%u stub\n", msdc_id);
    (void)msdc_id;
}
