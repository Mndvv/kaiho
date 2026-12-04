/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * UFS (UFSHCI @ 0x11270000, mediatek,mt8183-ufshci) block reader — T2.3b.
 *
 * The device boots from UFS (bl2_ext disables mmc0 when ufs boot). The
 * preloader/BL2 chain has already brought the UniPro link up (HS-G3, 1 lane)
 * and configured the LUs, so this driver reuses the controller rather than
 * re-running the vendor PHY/UniPro init: it probes the HCI state, reprograms
 * the UTP transfer-request list to kaiho-owned buffers, and issues polled
 * SCSI READ(10) commands.
 *
 * Logical units (from the device): LU0/LU1 = 4 MiB UFS boot LUNs,
 * LU2 = user area (all Android partitions, 4096-byte blocks).
 */
#pragma once
#include <lk/err.h>

/* Register / state probe: reads CAP/VER/HCS/HCE/UTRBA and logs them. */
status_t mt_ufs_probe(void);

/* Prepare the controller for polled transfers (program UTRL, run-stop). */
status_t mt_ufs_init(void);

/* Polled READ(10). lba is in the LUN's logical block units (LU2 = 4096 B).
 * buf must be physically contiguous (it is, being a kaiho static/heap buffer). */
status_t mt_ufs_read(uint32_t lun, uint64_t lba, uint32_t nblocks, void *buf);

/* Same read with an explicit READ(10) chunk size (blocks, 0 = default). Used by
 * the boot-time chunk benchmark; mt_ufs_read() uses the default chunk. */
status_t mt_ufs_read_blocks(uint32_t lun, uint64_t lba, uint32_t nblocks, void *buf,
                            uint32_t chunk_blocks);

/* Elapsed time and READ(10) command count of the last mt_ufs_read*() call. */
uint64_t mt_ufs_last_read_us(void);
uint32_t mt_ufs_last_read_cmds(void);

/* Rebuild HCE/link/lists after a failed transfer (clears a stuck doorbell).
 * Returns 0 on success, negative on the failing stage (see mt_ufs_init_stage). */
int mt_ufs_recover(void);

/* Read nbytes at a byte offset on a LUN, handling block alignment. */
status_t mt_ufs_read_bytes(uint32_t lun, uint64_t byte_off, size_t nbytes, void *buf);

/* Polled WRITE(10). Same rules as mt_ufs_read(): 4 KiB blocks, 4 KiB-aligned and
 * physically contiguous buf. Does NOT flush: call mt_ufs_sync_cache() after it if
 * the data has to outlive a reset. */
status_t mt_ufs_write_blocks(uint32_t lun, uint64_t lba, uint32_t nblocks, void *buf,
                             uint32_t chunk_blocks);

/* SYNCHRONIZE CACHE(10): push the device's volatile write cache to NAND. */
status_t mt_ufs_sync_cache(uint32_t lun);

/* Last error status for on-screen diagnostics. */
uint32_t mt_ufs_last_ocs(void);
uint32_t mt_ufs_last_is(void);
uint32_t mt_ufs_last_dbr(void);
uint32_t mt_ufs_last_rsp(void);

/* Failing init step: 0 = ok, 1 = hba_enable, 2 = link_startup, 3 = make_op. */
uint32_t mt_ufs_init_stage(void);

/* Last UIC command result code (UICARG2[7:0]); != 0 means the UniPro rejected
 * the last DME command even though the UIC command itself completed. */
uint32_t mt_ufs_last_uic_rc(void);
uint32_t mt_ufs_last_pwr_uic_rc(void);

/* Last-read HCS (controller status) for on-screen diagnostics. */
uint32_t mt_ufs_last_hcs(void);

/* Legacy link diagnostic field. Zero in the observation-only Path A. */
uint32_t mt_ufs_last_diag(void);

/* Zero-data SCSI TEST UNIT READY probe (command path vs data path). */
uint32_t mt_ufs_testcmd(uint32_t lun);
uint32_t mt_ufs_last_tur_ocs(void);
uint32_t mt_ufs_last_tur_rsp(void);

/* Dump UniPro link state + UIC error codes to the screen. */
void mt_ufs_link_dump(void);

/* Measure read throughput, then attempt the HS-G3 power-mode change and measure
 * again; leaves the link in whichever mode is faster. Fills rows 12/13. */
void mt_ufs_pwr_probe(void);

/* Drop the link back to PWM-G1 for the handoff and re-measure; fills row 14. */
void mt_ufs_link_restore(void);

/* Read-only controller/platform snapshot for an initialization failure. This
 * sends no UIC command and is safe even when HCE or the link is down. */
void mt_ufs_init_dump(void);
