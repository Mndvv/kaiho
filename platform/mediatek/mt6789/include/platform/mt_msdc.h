/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * MSDC / MMC block device — T2.3a stub (RAM-only) + T2.3b real.
 */
#pragma once
#include <lk/err.h>

status_t mt_msdc_init(void);
void mt_msdc_dump(void);

/* called by platform.c platform_init after clocks up.
 * Stub registers a RAM-backed bdev "msdc0" via lib/bio mem so that
 * partition/fs paths can be exercised without hardware. Real
 * SDHCI probe (11230000/11240000) replaces this in T2.3b after
 * fastboot boot validates register access.
 */
status_t mt_msdc_probe_and_register(void);

/* helpers */
unsigned int mt_msdc_present_mask(void); /* bitmask of probed MSDC ids */
