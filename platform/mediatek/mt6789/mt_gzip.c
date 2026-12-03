/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Minimal gzip / DEFLATE decompressor.
 *
 * The inflate core is a compact reference decoder derived from Mark Adler's
 * public-domain "puff" (zlib contrib), rewritten to propagate input-exhaustion
 * as an error flag instead of setjmp/longjmp (LK has no setjmp).
 */
#include <lk/debug.h>
#include <string.h>
#include <platform/mt_gzip.h>

#define MAXBITS  15
#define MAXLCODES 286
#define MAXDCODES 30
#define MAXCODES (MAXLCODES + MAXDCODES)
#define FIXLCODES 288

struct gz_state {
    unsigned char *out;
    unsigned long outlen;
    unsigned long outcnt;

    const unsigned char *in;
    unsigned long inlen;
    unsigned long incnt;
    int bitbuf;
    int bitcnt;
    int err;      /* set when input is exhausted */
};

static int gz_bits(struct gz_state *s, int need) {
    long val;
    if (s->err)
        return 0;
    val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->incnt == s->inlen) {
            s->err = 1;
            return 0;
        }
        val |= (long)(s->in[s->incnt++]) << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = (int)(val >> need);
    s->bitcnt -= need;
    return (int)(val & ((1L << need) - 1));
}

struct gz_huffman {
    short *count;
    short *symbol;
};

static int gz_stored(struct gz_state *s) {
    unsigned len;
    s->bitbuf = 0;
    s->bitcnt = 0;
    if (s->incnt + 4 > s->inlen)
        return 2;
    len = s->in[s->incnt++];
    len |= s->in[s->incnt++] << 8;
    if (s->in[s->incnt++] != (~len & 0xff) ||
        s->in[s->incnt++] != ((~len >> 8) & 0xff))
        return -2;
    if (s->incnt + len > s->inlen)
        return 2;
    if (s->out != 0) {
        if (s->outcnt + len > s->outlen)
            return 1;
        while (len--)
            s->out[s->outcnt++] = s->in[s->incnt++];
    } else {
        s->outcnt += len;
        s->incnt += len;
    }
    return 0;
}

static int gz_decode(struct gz_state *s, const struct gz_huffman *h) {
    int len, code, first, count, index;
    int bitbuf, left;
    short *next;

    if (s->err)
        return -10;
    bitbuf = s->bitbuf;
    left = s->bitcnt;
    code = first = index = 0;
    len = 1;
    next = h->count + 1;
    while (1) {
        while (left--) {
            code |= bitbuf & 1;
            bitbuf >>= 1;
            count = *next++;
            if (code - count < first) {
                s->bitbuf = bitbuf;
                s->bitcnt = (s->bitcnt - len) & 7;
                return h->symbol[index + (code - first)];
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
            len++;
        }
        left = (MAXBITS + 1) - len;
        if (left == 0)
            break;
        if (s->incnt == s->inlen) {
            s->err = 1;
            return -10;
        }
        bitbuf = s->in[s->incnt++];
        if (left > 8)
            left = 8;
    }
    return -10;
}

static int gz_construct(struct gz_huffman *h, const short *length, int n) {
    int symbol, len, left;
    short offs[MAXBITS + 1];

    for (len = 0; len <= MAXBITS; len++)
        h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++)
        (h->count[length[symbol]])++;
    if (h->count[0] == n)
        return 0;

    left = 1;
    for (len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0)
            return left;
    }

    offs[1] = 0;
    for (len = 1; len < MAXBITS; len++)
        offs[len + 1] = offs[len] + h->count[len];

    for (symbol = 0; symbol < n; symbol++)
        if (length[symbol] != 0)
            h->symbol[offs[length[symbol]]++] = symbol;

    return left;
}

static int gz_codes(struct gz_state *s, const struct gz_huffman *lencode,
                    const struct gz_huffman *distcode) {
    int symbol, len;
    unsigned dist;
    static const short lens[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dists[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577};
    static const short dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    do {
        symbol = gz_decode(s, lencode);
        if (symbol < 0)
            return symbol;
        if (symbol < 256) {
            if (s->out != 0) {
                if (s->outcnt == s->outlen)
                    return 1;
                s->out[s->outcnt] = symbol;
            }
            s->outcnt++;
        } else if (symbol > 256) {
            symbol -= 257;
            if (symbol >= 29)
                return -10;
            len = lens[symbol] + gz_bits(s, lext[symbol]);
            if (s->err)
                return 2;

            symbol = gz_decode(s, distcode);
            if (symbol < 0)
                return symbol;
            dist = dists[symbol] + gz_bits(s, dext[symbol]);
            if (s->err)
                return 2;
            if (dist > s->outcnt)
                return -11;

            if (s->out != 0) {
                if (s->outcnt + len > s->outlen)
                    return 1;
                while (len--) {
                    s->out[s->outcnt] = s->out[s->outcnt - dist];
                    s->outcnt++;
                }
            } else {
                s->outcnt += len;
            }
        }
    } while (symbol != 256);

    return 0;
}

static int gz_fixed(struct gz_state *s) {
    static int virgin = 1;
    static short lencnt[MAXBITS + 1], lensym[FIXLCODES];
    static short distcnt[MAXBITS + 1], distsym[MAXDCODES];
    static struct gz_huffman lencode, distcode;

    if (virgin) {
        int symbol;
        short lengths[FIXLCODES];

        lencode.count = lencnt;
        lencode.symbol = lensym;
        distcode.count = distcnt;
        distcode.symbol = distsym;

        for (symbol = 0; symbol < 144; symbol++)
            lengths[symbol] = 8;
        for (; symbol < 256; symbol++)
            lengths[symbol] = 9;
        for (; symbol < 280; symbol++)
            lengths[symbol] = 7;
        for (; symbol < FIXLCODES; symbol++)
            lengths[symbol] = 8;
        gz_construct(&lencode, lengths, FIXLCODES);

        for (symbol = 0; symbol < MAXDCODES; symbol++)
            lengths[symbol] = 5;
        gz_construct(&distcode, lengths, MAXDCODES);

        virgin = 0;
    }

    return gz_codes(s, &lencode, &distcode);
}

static int gz_dynamic(struct gz_state *s) {
    int nlen, ndist, ncode;
    int index;
    int err;
    short lengths[MAXCODES];
    short lencnt[MAXBITS + 1], lensym[MAXLCODES];
    short distcnt[MAXBITS + 1], distsym[MAXDCODES];
    struct gz_huffman lencode, distcode;
    static const short order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    lencode.count = lencnt;
    lencode.symbol = lensym;
    distcode.count = distcnt;
    distcode.symbol = distsym;

    nlen = gz_bits(s, 5) + 257;
    ndist = gz_bits(s, 5) + 1;
    ncode = gz_bits(s, 4) + 4;
    if (s->err)
        return 2;
    if (nlen > MAXLCODES || ndist > MAXDCODES)
        return -3;

    for (index = 0; index < ncode; index++)
        lengths[order[index]] = gz_bits(s, 3);
    for (; index < 19; index++)
        lengths[order[index]] = 0;
    if (s->err)
        return 2;

    err = gz_construct(&lencode, lengths, 19);
    if (err != 0)
        return -4;

    index = 0;
    while (index < nlen + ndist) {
        int symbol, len;

        symbol = gz_decode(s, &lencode);
        if (symbol < 0)
            return symbol;
        if (symbol < 16) {
            lengths[index++] = symbol;
        } else {
            len = 0;
            if (symbol == 16) {
                if (index == 0)
                    return -5;
                len = lengths[index - 1];
                symbol = 3 + gz_bits(s, 2);
            } else if (symbol == 17) {
                symbol = 3 + gz_bits(s, 3);
            } else {
                symbol = 11 + gz_bits(s, 7);
            }
            if (s->err)
                return 2;
            if (index + symbol > nlen + ndist)
                return -6;
            while (symbol--)
                lengths[index++] = len;
        }
    }

    if (lengths[256] == 0)
        return -9;

    err = gz_construct(&lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1]))
        return -7;

    err = gz_construct(&distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1]))
        return -8;

    return gz_codes(s, &lencode, &distcode);
}

/* Raw DEFLATE stream (no zlib/gzip wrapper). */
static int gz_inflate_raw(unsigned char *dest, unsigned long *destlen,
                          const unsigned char *source, unsigned long *sourcelen) {
    struct gz_state s;
    int last, type, err;

    s.out = dest;
    s.outlen = *destlen;
    s.outcnt = 0;
    s.in = source;
    s.inlen = *sourcelen;
    s.incnt = 0;
    s.bitbuf = 0;
    s.bitcnt = 0;
    s.err = 0;

    do {
        last = gz_bits(&s, 1);
        type = gz_bits(&s, 2);
        if (s.err) {
            err = 2;
            break;
        }
        err = (type == 0) ? gz_stored(&s) :
              (type == 1) ? gz_fixed(&s) :
              (type == 2) ? gz_dynamic(&s) : -1;
        if (err != 0)
            break;
    } while (!last);

    if (err <= 0) {
        *destlen = s.outcnt;
        *sourcelen = s.incnt;
    }
    return err;
}

int gz_inflate(const void *src, size_t src_len, void *dst, size_t dst_cap, size_t *out_len) {
    const unsigned char *in = (const unsigned char *)src;
    size_t p = 0;

    if (src_len < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8)
        return -1;

    unsigned int flg = in[3];
    p = 10;
    if (flg & 0x04) { /* FEXTRA */
        if (p + 2 > src_len)
            return -1;
        unsigned int xlen = in[p] | (in[p + 1] << 8);
        p += 2 + xlen;
    }
    if (flg & 0x08) { /* FNAME */
        while (p < src_len && in[p]) p++;
        p++;
    }
    if (flg & 0x10) { /* FCOMMENT */
        while (p < src_len && in[p]) p++;
        p++;
    }
    if (flg & 0x02) /* FHCRC */
        p += 2;
    if (p + 8 > src_len)
        return -1;

    unsigned long destlen = dst_cap;
    unsigned long srclen = src_len - p;
    int err = gz_inflate_raw((unsigned char *)dst, &destlen, in + p, &srclen);
    if (err != 0) {
        dprintf(CRITICAL, "gz_inflate: error %d (in %zu bytes)\n", err, src_len);
        return err;
    }
    if (out_len)
        *out_len = destlen;
    return 0;
}

/* zlib (RFC 1950) wrapper: 2-byte header, raw DEFLATE, 4-byte adler32. Used to
 * unpack pstore records (CONFIG_PSTORE_DEFLATE_COMPRESS). */
int gz_inflate_zlib(const void *src, size_t src_len, void *dst, size_t dst_cap,
                    size_t *out_len, size_t *consumed) {
    const unsigned char *in = (const unsigned char *)src;

    if (src_len < 8)
        return -1;
    if ((in[0] & 0x0f) != 8 || (in[0] & 0x20))   /* CM=deflate, no preset dict */
        return -1;
    if ((((unsigned int)in[0] << 8) | in[1]) % 31)
        return -1;

    unsigned long destlen = dst_cap;
    unsigned long srclen = src_len - 2;
    int err = gz_inflate_raw((unsigned char *)dst, &destlen, in + 2, &srclen);
    if (err != 0)
        return err;
    if (out_len)
        *out_len = destlen;
    if (consumed) {
        size_t n = srclen + 2 + 4;   /* header + deflate + adler32 */
        *consumed = (n > src_len) ? src_len : n;
    }
    return 0;
}
