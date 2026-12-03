/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Minimal gzip (RFC 1952 / DEFLATE RFC 1951) decompressor.
 *
 * The GKI kernel shipped in boot_a is gzip-compressed ("Image.gz"), so the
 * loader must inflate it before handoff. The inflate core is a compact
 * reference-style decoder (no dynamic allocation, no setjmp).
 */
#pragma once
#include <sys/types.h>

/* Inflate a gzip stream at src (src_len bytes) into dst (dst_cap bytes).
 * On success returns 0 and stores the uncompressed size in *out_len.
 * Negative on malformed input; positive on truncated input / output overflow. */
int gz_inflate(const void *src, size_t src_len, void *dst, size_t dst_cap, size_t *out_len);

/* Inflate one zlib (RFC 1950) stream at src into dst. Same return convention as
 * gz_inflate, plus *consumed = input bytes used (header + deflate + adler32), so
 * a caller walking a buffer of concatenated streams can step to the next one. */
int gz_inflate_zlib(const void *src, size_t src_len, void *dst, size_t dst_cap,
                    size_t *out_len, size_t *consumed);
