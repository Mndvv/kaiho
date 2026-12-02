/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * PERICFG / TOPCKGEN clock helper — T2.3 stub (RAM-only, no flash).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

void mt_clock_init(void);

/* Generic PERICFG PDN clear/set: reg_offset from PERICFG_BASE (e.g. 0x10 = PDN0) */
void mt_pericfg_enable_clock(uint32_t reg_offset, uint32_t bit);
void mt_pericfg_disable_clock(uint32_t reg_offset, uint32_t bit);

/* MSDC-specific — enables TOPCKGEN + PERICFG clocks for MSDC0/1.
 * Stub for T2.3a: ungates candidate PDN bits and logs. Real divider/mux
 * sequencing (TOPCKGEN) deferred until MSDC probe validates on hardware
 * via fastboot boot.
 */
void mt_msdc_clock_enable(unsigned int msdc_id);
void mt_msdc_clock_disable(unsigned int msdc_id);

/* APXGPT already handled by mt_gpt.c gpt_power_on() (PERICFG+0x10 bit13).
 * Exposed here for visibility.
 */
#define AP_PERI_GLOBALCON_PDN0  (PERICFG_BASE + 0x10)
#define AP_PERI_GLOBALCON_PDN1  (PERICFG_BASE + 0x14)
