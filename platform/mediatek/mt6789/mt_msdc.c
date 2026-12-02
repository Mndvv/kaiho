/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * MSDC stub — registers a RAM-backed BIO device so that
 * lib/bio + lib/partition + lib/bcache + lib/fs + lib/fs/ext2
 * can be linked and exercised before real SDHCI (0x11230000).
 *
 * T2.3a: stub only. T2.3b replaces mem backing with real MSDC
 * PIO/DMA using TOPCKGEN/PERICFG clocks (mt_clock.c) and IRQ 0x83/0x87.
 * EMI 0x10203000 is pass-through (no init needed — just mapped).
 *
 * Keep RAM-only gate: no fastboot flash lk.
 */
#include <lk/debug.h>
#include <lk/err.h>
#include <stdlib.h>
#include <string.h>
#include <lib/bio.h>
#include <lib/partition.h>
#include <platform/mt_typedefs.h>
#include <platform/mt_reg_base.h>
#include <platform/mt_clock.h>
#include <platform/mt_msdc.h>

#define MSDC_STUB_BLOCKS 8192 /* 4 MiB stub (8192*512) — enough for partition publish test */

static uint8_t *msdc_stub_buf;
static unsigned int present_mask;

static void dump_msdc_regs(unsigned int id) {
    uint32_t base = (id == 0) ? MSDC0_BASE : (id == 1) ? MSDC1_BASE : (id == 2) ? MSDC2_BASE : MSDC3_BASE;
    /* Read MSDC_CFG (offset 0x0) and MSDC_INT (0x2c) if mapped — expect non-zero after preloader. */
    uint32_t cfg = DRV_Reg32(base + 0x00);
    uint32_t sta = DRV_Reg32(base + 0x2c);
    dprintf(INFO, "msdc%u reg base 0x%08x CFG 0x%08x INT 0x%08x\n", id, base, cfg, sta);
}

status_t mt_msdc_probe_and_register(void) {
    /* Clock ungate (stub: broad PDN clear) */
    mt_msdc_clock_enable(0);
    mt_msdc_clock_enable(1);

    /* EMI check — log EMI_CONN to prove mapping alive */
    {
        uint32_t emi_cona = DRV_Reg32(EMI_BASE + 0x0);
        dprintf(INFO, "msdc: EMI 0x10203000 -> 0x%08x (probe)\n", emi_cona);
    }

    /* Register dump for bring-up visibility */
    dump_msdc_regs(0);
    dump_msdc_regs(1);

    /* Stub BIO device: RAM-backed "msdc0" (eMMC alias).
     * This is NOT the real eMMC; it merely validates that the VFS
     * mount path works: bio → partition → bcache → ext2 → fs_mount.
     * Real UFS/MSDC supersedes this in T2.3b.
     *
     * The actual /data/linux/ubuntu.img path (ext4 on userdata) will
     * be mounted via bio subdevice after real block driver lands.
     * Until then, callers get ERR_NOT_SUPPORTED if they try to open
     * the backing store — shell shows "stub" status.
     */
    msdc_stub_buf = (uint8_t *)malloc(MSDC_STUB_BLOCKS * 512);
    if (!msdc_stub_buf) {
        dprintf(CRITICAL, "msdc: stub alloc %u blocks failed\n", MSDC_STUB_BLOCKS);
        return ERR_NO_MEMORY;
    }
    memset(msdc_stub_buf, 0, MSDC_STUB_BLOCKS * 512);

    /* Minimal MBR so partition_publish can find it (optional).
     * Write MBR sig 0x55AA at 510/511; leave partitions zero.
     * Real GPT/MBR parsing for UFS will be added with real driver.
     */
    msdc_stub_buf[510] = 0x55;
    msdc_stub_buf[511] = 0xAA;

    int ret = create_membdev("msdc0", msdc_stub_buf, MSDC_STUB_BLOCKS * 512);
    if (ret != 0) {
        dprintf(CRITICAL, "msdc: create_membdev msdc0 failed %d\n", ret);
        free(msdc_stub_buf);
        msdc_stub_buf = NULL;
        return ret;
    }
    present_mask |= (1u << 0);
    dprintf(INFO, "msdc: stub bdev msdc0 registered (%u blocks, RAM-backed). Real MSDC probe deferred to T2.3b.\n",
            MSDC_STUB_BLOCKS);

    /* Try partition publish (will find only MBR sig, 0 real parts — harmless).
     * offset is byte offset; 0 = first 512B block.
     */
    (void)partition_publish("msdc0", 0);

    bdev_t *dev = bio_open("msdc0");
    if (dev) {
        dprintf(INFO, "msdc: bio_open msdc0 ok total_size %lld block_size %zu\n",
                (long long)dev->total_size, dev->block_size);
        bio_close(dev);
    }

    return NO_ERROR;
}

status_t mt_msdc_init(void) {
    return mt_msdc_probe_and_register();
}

unsigned int mt_msdc_present_mask(void) {
    return present_mask;
}

void mt_msdc_dump(void) {
    dprintf(INFO, "msdc present_mask 0x%x stub_blocks %u\n", present_mask, MSDC_STUB_BLOCKS);
    bio_dump_devices();
    dump_msdc_regs(0);
    dump_msdc_regs(1);
}
