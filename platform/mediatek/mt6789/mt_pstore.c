/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * ramoops/pstore capture and readback — see include/platform/mt_pstore.h.
 *
 * Layout of one pstore zone (fs/pstore/ram.c, kernel 5.10):
 *
 *   struct persistent_ram_buffer {
 *       u32 sig;   0x43474244  "DBGC"
 *       u32 start; ring write cursor
 *       u32 size;  capacity of the data area
 *       u8  data[];
 *   };
 *
 * Zones are page aligned inside the reserved window, so we find them by
 * scanning for the signature and then walk the ring (start..size, 0..start) to
 * keep the records in the order they were written. With
 * CONFIG_PSTORE_DEFLATE_COMPRESS every write is a zlib stream; the scan also
 * accepts plain text so an uncompressed build reads the same way.
 */
#include <lk/debug.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <arch/ops.h>
#include <platform/mt_typedefs.h>
#include <platform/mt_gzip.h>
#include <platform/mt_pstore.h>

extern void kaiho_fb_text_px(uint32_t y, uint32_t scale, uint32_t fg, uint32_t bg, const char *s);

#define PSTORE_KVA(pa) ((uint8_t *)(uintptr_t)((pa) | 0xffff000000000000ULL))

#define PRB_SIG        0x43474244u   /* "DBGC" persistent_ram_buffer.sig */
#define JUMP_MAGIC     0x4A4D5044u   /* "JMPD" */

/* Sizes handed to the kernel: one 256 KiB panic record (plus two spares),
 * 256 KiB console ring, 1 MiB pmsg ring. */
#define RAMOOPS_RECORD  0x00040000
#define RAMOOPS_CONSOLE 0x00040000
#define RAMOOPS_PMSG    0x00100000

/* The log block has its own pixel origin and cell size. It starts at the same
 * y as the old 24 px block (status row 45 => (21+45)*24 = 1584), below the
 * damaged band of the test panel, but at 16 px cells: 68 columns of the
 * 1088 px panel instead of 44, so a kernel trace line is not cut mid-word.
 * 30 rows run y=1584..2064.
 *
 * 68 columns is the whole panel, so a longer line (an arm64 oops header is
 * 76-90 chars) cannot be cut and still make sense: it wraps onto the next row
 * instead. And the window starts at the oops header rather than a fixed
 * 30-line tail, because the header (ESR, faulting address, pc/lr) is the only
 * part of a dump that names the fault — the register dump is what gets cut. */
#define PSTORE_PX_Y     1584u
#define PSTORE_SCALE    2u
#define LOG_ROWS        30
#define LOG_COLS        68

/* One line of the log block, at the block's own (small) cell size. */
static void log_line(uint32_t i, const char *s) {
    kaiho_fb_text_px(PSTORE_PX_Y + i * 8u * PSTORE_SCALE, PSTORE_SCALE,
                     0xFFFFFFFFu, 0xFF000000u, s);
}

static uint32_t ld32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void st32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Rolling text buffer: always keeps the newest chars of the log. */
static char log_text[4096];
static size_t log_len;

static void log_put(const char *s, size_t n) {
    if (n > sizeof(log_text)) {
        s += n - sizeof(log_text);
        n = sizeof(log_text);
        log_len = 0;
    }
    if (log_len + n > sizeof(log_text)) {
        size_t drop = log_len + n - sizeof(log_text);
        memmove(log_text, log_text + drop, log_len - drop);
        log_len -= drop;
    }
    memcpy(log_text + log_len, s, n);
    log_len += n;
}

static bool zlib_header(const uint8_t *p, size_t left) {
    if (left < 8)
        return false;
    if ((p[0] & 0x0f) != 8)          /* CM = deflate */
        return false;
    if (p[0] & 0x20)                 /* FDICT unsupported here */
        return false;
    return ((p[0] << 8) | p[1]) % 31 == 0;
}

/* Walk one zone body in order: compressed records and/or plain text. */
static void scan_body(const uint8_t *data, size_t len) {
    static char out[4096];
    size_t p = 0;

    while (p < len) {
        if (zlib_header(data + p, len - p)) {
            size_t used = 0, outlen = 0;
            if (gz_inflate_zlib(data + p, len - p, out, sizeof(out),
                                &outlen, &used) == 0 && used > 0) {
                log_put(out, outlen);
                p += used;
                continue;
            }
        }
        /* Plain printable run (uncompressed build, or slack between records). */
        size_t q = p, n = 0;
        while (q < len && (data[q] == '\n' || data[q] == '\r' ||
                           (data[q] >= 0x20 && data[q] < 0x7f))) {
            q++;
            n++;
        }
        if (n) {
            log_put((const char *)data + p, n);
            p = q;
        } else {
            p++;
        }
    }
}

int mt_pstore_add_dt(void *fdt) {
    int rmem = fdt_path_offset(fdt, "/reserved-memory");
    if (rmem < 0)
        return rmem;

    int n = fdt_add_subnode(fdt, rmem, "ramoops@6a000000");
    if (n < 0)
        return n;
    int rc = fdt_setprop_string(fdt, n, "compatible", "ramoops");
    if (rc)
        return rc;
    fdt32_t reg[4] = {
        cpu_to_fdt32((uint32_t)(MT_PSTORE_PA >> 32)),
        cpu_to_fdt32((uint32_t)MT_PSTORE_PA),
        cpu_to_fdt32(0),
        cpu_to_fdt32((uint32_t)MT_PSTORE_SIZE),
    };
    rc = fdt_setprop(fdt, n, "reg", reg, sizeof(reg));
    if (rc)
        return rc;
    rc = fdt_setprop_u32(fdt, n, "record-size", RAMOOPS_RECORD);
    if (rc)
        return rc;
    rc = fdt_setprop_u32(fdt, n, "console-size", RAMOOPS_CONSOLE);
    if (rc)
        return rc;
    rc = fdt_setprop_u32(fdt, n, "pmsg-size", RAMOOPS_PMSG);
    if (rc)
        return rc;
    rc = fdt_setprop(fdt, n, "no-map", NULL, 0);
    if (rc)
        return rc;

    /* Marker page: kept out of the kernel's allocator so the CMA pool that
     * ssmr requests cannot land on it. */
    n = fdt_add_subnode(fdt, rmem, "kaiho-jumpmark@6c000000");
    if (n < 0)
        return n;
    rc = fdt_setprop_string(fdt, n, "compatible", "kaiho,jumpmark");
    if (rc)
        return rc;
    fdt32_t mreg[4] = {
        cpu_to_fdt32((uint32_t)(MT_JUMPMARK_PA >> 32)),
        cpu_to_fdt32((uint32_t)MT_JUMPMARK_PA),
        cpu_to_fdt32(0),
        cpu_to_fdt32((uint32_t)MT_JUMPMARK_SIZE),
    };
    rc = fdt_setprop(fdt, n, "reg", mreg, sizeof(mreg));
    if (rc)
        return rc;
    return fdt_setprop(fdt, n, "no-map", NULL, 0);
}

uint32_t mt_pstore_get_jump_count(void) {
    uint8_t *m = PSTORE_KVA(MT_JUMPMARK_PA);
    arch_invalidate_cache_range((addr_t)(uintptr_t)m, 64);
    if (ld32(m) != JUMP_MAGIC)
        return 0;
    return ld32(m + 4);
}

void mt_pstore_mark_jump(void) {
    uint8_t *m = PSTORE_KVA(MT_JUMPMARK_PA);
    arch_invalidate_cache_range((addr_t)(uintptr_t)m, 64);
    uint32_t n = (ld32(m) == JUMP_MAGIC) ? ld32(m + 4) : 0;
    st32(m, JUMP_MAGIC);
    st32(m + 4, n + 1);
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)m, 64);
    __asm__ volatile("dsb sy" ::: "memory");
}

static void scan_text(const uint8_t *p, size_t n) {
    size_t i = 0;
    while (i < n) {
        size_t q = i;
        while (q < n && (p[q] == '\n' || p[q] == '\r' ||
                         (p[q] >= 0x20 && p[q] < 0x7f)))
            q++;
        if (q - i >= 24) {
            log_put((const char *)p + i, q - i);
            log_put("\n", 1);
        }
        i = (q > i) ? q : i + 1;
    }
}

/* Offset of the newest line that names the fault, or log_len when the log has
 * no oops in it. The arm64 fault path prints "Unable to handle kernel paging
 * request at virtual address ..." just before "Internal error: Oops: ...", so
 * keep the line before it for context when it is there. */
static size_t oops_window_start(void) {
    static const char page[] = "Unable to handle kernel";
    static const char oops[] = "Internal error:";
    size_t at = log_len;

    /* The marker sits behind the "[ 0.669020][  T1] " printk prefix, so match
     * anywhere and then rewind to the start of that line. */
    for (size_t i = 0; i + sizeof(oops) - 1 <= log_len; i++) {
        if (memcmp(log_text + i, oops, sizeof(oops) - 1))
            continue;
        at = i;
        break;
    }
    if (at == log_len)
        return at;
    while (at && log_text[at - 1] != '\n')
        at--;

    /* The fault path prints the abort description (address, ESR, ISS, pgtable)
     * between the two markers, which is a dozen lines: look back far enough to
     * cross it, and take the nearest match so an older record's line is not
     * picked up instead. */
    size_t back = (at > 1600) ? at - 1600 : 0;
    for (size_t i = at; i > back; i--) {
        size_t p = i - 1;
        if (p + sizeof(page) - 1 > at || memcmp(log_text + p, page, sizeof(page) - 1))
            continue;
        at = p;
        while (at && log_text[at - 1] != '\n')
            at--;
        break;
    }
    return at;
}

void mt_pstore_show_prev(void) {
    uint8_t *base = PSTORE_KVA(MT_PSTORE_PA);
    unsigned bufs = 0;

    log_len = 0;
    for (size_t off = 0; off + 64 < MT_PSTORE_SIZE; off += 4096) {
        if (ld32(base + off) != PRB_SIG)
            continue;
        uint32_t start = ld32(base + off + 4);
        uint32_t size = ld32(base + off + 8);
        /* Trust the signature, not a computed layout: the zone sizes the
         * kernel picks depend on dump-oops and on how it splits the region,
         * and rejecting a real header over that reads as "never written". */
        if (!size || size > MT_PSTORE_SIZE)
            continue;
        bufs++;
        if (start > size)
            start = 0;
        const uint8_t *data = base + off + 12;
        scan_body(data + start, size - start);
        scan_body(data, start);
    }

    char line[LOG_COLS + 1];
    if (!log_len) {
        /* Zones may be missing, or present with bodies this reader cannot
         * decode (record headers, compression). Either way fall back to raw
         * text in the window before reporting nothing: a panic trace that is
         * half-binary is still worth seeing. */
        scan_text(base, MT_PSTORE_SIZE);
    }
    if (!log_len) {
        uint32_t nz = 0;
        for (size_t off = 0; off < 0x8000; off += 4)
            if (ld32(base + off))
                nz++;
        snprintf(line, sizeof(line), "L prv pstore none %u zone(s) %08x/%08x nz=%u",
                 bufs, (unsigned)ld32(base), (unsigned)ld32(base + 4096), (unsigned)nz);
        log_line(0, line);
        return;
    }

    /* Anchor the window on the oops header. Cutting at a fixed 30-line tail
     * dropped it (a register dump alone is longer than that), and the header
     * is the only part of a dump that says what faulted and on which address. */
    size_t from = oops_window_start();
    if (from >= log_len) {
        /* No oops in the log: show the tail, as before — but start at the top
         * when the whole log is shorter than the window, or a short log would
         * draw nothing at all. */
        from = 0;
        unsigned seen = 0;
        for (size_t i = log_len; i > 0;) {
            i--;
            if (log_text[i] == '\n' && ++seen > LOG_ROWS) {
                from = i + 1;
                break;
            }
        }
    }
    char hdr[LOG_COLS + 1];
    if (bufs)
        snprintf(hdr, sizeof(hdr), "L prv kernel log, %u zone(s), oops:", bufs);
    else
        snprintf(hdr, sizeof(hdr), "L prv raw text, no DBGC sig:");
    log_line(0, hdr);

    uint32_t row = 1;
    size_t i = from;
    while (i < log_len && row < 1u + LOG_ROWS) {
        size_t n = 0;
        /* Fill one row; a line longer than that wraps onto the next row
         * instead of losing its tail. */
        while (n < LOG_COLS && i < log_len) {
            if (log_text[i] == '\n') {
                i++;
                break;
            }
            line[n++] = log_text[i++];
        }
        while (n && line[n - 1] == '\r')
            n--;
        for (size_t k = 0; k < n; k++)
            if ((unsigned char)line[k] < 0x20 || (unsigned char)line[k] > 0x7e)
                line[k] = '.';
        line[n] = '\0';
        log_line(row++, line);
    }
}
