/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * DTB loader — T2.3a stub.
 *
 * Two publish paths (handover §1 SBC):
 *   PRIMARY (default): boot.img v2 embeds DTB at dtb_offset (0x0bc08000),
 *     via mkbootimg --dtb stock/lk_main_dtb.dtb. kaiho as kernel reads it
 *     from boot header; lk_main_dtb partition untouched.
 *   ALTERNATE: lk_main_dtb partition (0x2785D0, 195699) if boot.img DTB
 *     absent — deferred until MSDC/UFS BIO can read raw partition.
 *
 * This stub validates FDT header (d00dfeed) from a known SRAM carve-out
 * or from a synthetic in-RAM DTB injected by fastboot boot. Real
 * platform_load_device_tree() is called from platform_init after
 * MSDC/BIO up.
 */
#pragma once
#include <lk/err.h>

status_t platform_load_device_tree(void);
const void *mt_dtb_get(void);
size_t mt_dtb_size(void);
void mt_dtb_dump(void);
