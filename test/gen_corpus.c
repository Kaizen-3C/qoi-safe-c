/* gen_corpus.c -- deterministic corpus generator.
 *
 * Writes corpus/valid/*  (roundtrip-encoded well-formed images) and
 * corpus/hostile/*  (hand-crafted adversarial inputs). Uses the reference
 * encoder for the valid set so the happy path is genuine QOI. The hand-made
 * set comes first and is unchanged; the widened set after it (gen_widened)
 * draws from a fixed-seed PRNG, so the whole corpus is still reproducible
 * byte-for-byte.
 */
#define QOI_IMPLEMENTATION
#define QOI_NO_STDIO
#include "../vendor/qoi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_dir[400];

static void wr(const char *sub, const char *name, const void *buf, size_t n) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s/%s", g_dir, sub, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    if (n && fwrite(buf, 1, n, f) != n) { perror("fwrite"); exit(1); }
    fclose(f);
}

static void gen_valid(const char *name, int w, int h, int ch, int mode) {
    unsigned char *img = (unsigned char *)malloc((size_t)w * h * ch);
    for (int i = 0; i < w * h; i++) {
        unsigned char *p = img + (size_t)i * ch;
        switch (mode) {
            case 0: p[0] = (i * 7) & 0xff; p[1] = (i * 5) & 0xff; p[2] = (i * 3) & 0xff; break;
            case 1: p[0] = 128; p[1] = 64; p[2] = 32; break;
            case 2: p[0] = (i & 1) ? 200 : 10; p[1] = (i & 2) ? 200 : 10; p[2] = (i & 4) ? 200 : 10; break;
            default: p[0] = p[1] = p[2] = 0; break;
        }
        if (ch == 4) p[3] = (mode == 2) ? (unsigned char)((i * 11) & 0xff) : 255;
    }
    qoi_desc d;
    d.width = (unsigned)w; d.height = (unsigned)h;
    d.channels = (unsigned char)ch; d.colorspace = 0;
    int outlen = 0;
    void *enc = qoi_encode(img, &d, &outlen);
    if (!enc) { fprintf(stderr, "encode failed %s\n", name); exit(1); }
    wr("valid", name, enc, (size_t)outlen);
    free(enc);
    free(img);
}

static void put32(unsigned char *b, unsigned v) {
    b[0] = (unsigned char)(v >> 24); b[1] = (unsigned char)(v >> 16);
    b[2] = (unsigned char)(v >> 8);  b[3] = (unsigned char)v;
}

/* write a 14-byte header into b, return the offset past it */
static int hdr(unsigned char *b, unsigned w, unsigned h, unsigned char ch, unsigned char cs) {
    memcpy(b, "qoif", 4);
    put32(b + 4, w);
    put32(b + 8, h);
    b[12] = ch;
    b[13] = cs;
    return 14;
}

static const unsigned char PAD[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };

/* ======================================================================
 * Widened envelope.
 *
 * Everything below is generated from one fixed-seed PRNG (splitmix64,
 * seed WIDE_SEED), so it is reproducible byte-for-byte. All names start
 * with "w_" and none of the hand-made files above is changed. Groups:
 *
 *   valid/w_img_*    reference-encoded images over a size grid (1x1, 1xN,
 *                    Nx1, primes, run-length-straddling widths, up to
 *                    256x256) x channels 3/4 x seven content styles that
 *                    steer the encoder into each op (noise -> RGB/RGBA,
 *                    smooth -> DIFF/LUMA, palette -> INDEX incl. hash
 *                    collisions, runs -> RUN incl. 62/63/124 and runs that
 *                    cross row ends and reach the last pixel, alpha ->
 *                    RGBA, wrap -> 0/255 wraparound deltas, mixed rows),
 *                    both colorspace bytes
 *   valid/w_rnd_*    random sizes 1..300 x random style/channels
 *   valid/w_run_*    one colour change then a run of exactly L pixels,
 *                    L in 1..64, 120..130, 185..190, 1000 (mid-image and
 *                    to-end-of-image)
 *   valid/w_big_*    larger images: 1024x1024, 2048x2048, 4000x3, 3x4000
 *   valid/w_base_*   the base files the damage groups below start from
 *   hostile/w_ops_*  hand-made streams: every DIFF byte, every LUMA first
 *                    byte against every second byte, every INDEX slot
 *                    (empty table and filled), every RUN length byte
 *   hostile/w_trunc_*    five valid files cut at every offset (the first 1200
 *                        for the largest); every third cut also with a fresh
 *                        8-byte end marker re-appended
 *   hostile/w_flip_*     single-bit flips and byte overwrites at seeded
 *                        offsets (header included)
 *   hostile/w_stream_*   valid header + random chunk bytes (random length,
 *                        end marker present / missing)
 *   hostile/w_hdr_*      channel byte and colorspace byte sweeps, magic
 *                        corruption, width/height at and around the
 *                        400M-pixel cap (rejects, plus two accepted
 *                        near-cap headers with a 1-chunk stream), and an
 *                        accepted 4096x4096 header with a short stream
 *   hostile/w_tail_*     trailing data after the last pixel, an end marker
 *                        planted mid-stream, padding missing / short
 * ====================================================================== */

#define WIDE_SEED 0x716F69665EEDull   /* "qoif" + 5EED */

static unsigned long long g_rng = WIDE_SEED;

static unsigned long long rnd64(void) {
    unsigned long long z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static unsigned rnd(unsigned n) { return (unsigned)(rnd64() % n); }

static unsigned char clamp8(int v) { return (unsigned char)(v & 0xff); }

/* style: 0 noise, 1 smooth, 2 palette, 3 runs, 4 alpha, 5 wrap, 6 mixed rows */
static void fill_style(unsigned char *img, int w, int h, int ch, int style) {
    unsigned char pal[96][4];
    int K = 2 + (int)rnd(94);            /* >64 colours forces index reuse/collisions */
    for (int k = 0; k < K; k++)
        for (int c = 0; c < 4; c++) pal[k][c] = (unsigned char)rnd(256);
    int pr = (int)rnd(256), pg = (int)rnd(256), pb = (int)rnd(256), pa = 255;
    int runleft = 0;
    unsigned char cur[4] = { 0, 0, 0, 255 };
    static const int runlens[] = { 1, 2, 61, 62, 63, 64, 123, 124, 125, 200 };
    for (int y = 0; y < h; y++) {
        int st = style == 6 ? (int)rnd(6) : style;
        for (int x = 0; x < w; x++) {
            unsigned char *p = img + ((size_t)y * w + x) * ch;
            unsigned char v[4];
            switch (st) {
            case 0:
                v[0] = (unsigned char)rnd(256); v[1] = (unsigned char)rnd(256);
                v[2] = (unsigned char)rnd(256); v[3] = (unsigned char)rnd(256);
                break;
            case 1: {
                if (rnd(4)) {            /* DIFF-sized step */
                    pr += (int)rnd(4) - 2; pg += (int)rnd(4) - 2; pb += (int)rnd(4) - 2;
                } else {                 /* LUMA-sized step (and sometimes beyond) */
                    int dg = (int)rnd(80) - 40;
                    pg += dg; pr += dg + (int)rnd(20) - 10; pb += dg + (int)rnd(20) - 10;
                }
                v[0] = clamp8(pr); v[1] = clamp8(pg); v[2] = clamp8(pb); v[3] = 255;
                break; }
            case 2: {
                int k = (int)rnd((unsigned)K);
                v[0] = pal[k][0]; v[1] = pal[k][1]; v[2] = pal[k][2];
                v[3] = rnd(3) ? 255 : pal[k][3];
                break; }
            case 3:
                if (runleft <= 0) {
                    runleft = rnd(2) ? runlens[rnd(10)] : 1 + (int)rnd(300);
                    int k = (int)rnd((unsigned)K);
                    memcpy(cur, pal[k], 4);
                    if (rnd(2)) cur[3] = 255;
                }
                runleft--;
                memcpy(v, cur, 4);
                break;
            case 4:
                pr += (int)rnd(4) - 2; pg += (int)rnd(4) - 2; pb += (int)rnd(4) - 2;
                { unsigned a = rnd(4); pa = a == 0 ? 0 : a == 1 ? 255 : a == 2 ? pa : (int)rnd(256); }
                v[0] = clamp8(pr); v[1] = clamp8(pg); v[2] = clamp8(pb); v[3] = (unsigned char)pa;
                break;
            default: {                   /* 5: hover around 0/255 so deltas wrap */
                for (int c = 0; c < 3; c++) {
                    int b = rnd(2) ? 0 : 255;
                    v[c] = clamp8(b + (int)rnd(5) - 2);
                }
                v[3] = rnd(5) ? 255 : clamp8((int)rnd(5) - 2);
                break; }
            }
            p[0] = v[0]; p[1] = v[1]; p[2] = v[2];
            if (ch == 4) p[3] = v[3];
        }
    }
}

static unsigned char *encode_img(const unsigned char *img, int w, int h, int ch, int cs,
                                 int *outlen) {
    qoi_desc d;
    d.width = (unsigned)w; d.height = (unsigned)h;
    d.channels = (unsigned char)ch; d.colorspace = (unsigned char)cs;
    unsigned char *enc = (unsigned char *)qoi_encode(img, &d, outlen);
    if (!enc) { fprintf(stderr, "encode failed %dx%dx%d\n", w, h, ch); exit(1); }
    return enc;
}

/* Generate, encode and write one styled image; returns the encoding if keep. */
static unsigned char *styled(const char *name, int w, int h, int ch, int cs, int style,
                             int keep, int *outlen) {
    unsigned char *img = (unsigned char *)malloc((size_t)w * h * ch);
    if (!img) { perror("malloc"); exit(1); }
    fill_style(img, w, h, ch, style);
    int n = 0;
    unsigned char *enc = encode_img(img, w, h, ch, cs, &n);
    free(img);
    wr("valid", name, enc, (size_t)n);
    if (outlen) *outlen = n;
    if (!keep) { free(enc); return NULL; }
    return enc;
}

static void gen_widened(void) {
    char nm[128];
    unsigned char *b = (unsigned char *)malloc(1 << 16);
    int n;

    /* ---- valid: size grid x channels x style ---- */
    static const int sizes[][2] = {
        {1,1},{1,2},{2,1},{1,61},{1,62},{1,63},{1,64},{62,1},{63,1},{64,1},{1,200},{200,1},
        {3,3},{7,9},{8,8},{13,17},{31,33},{62,2},{63,2},{64,64},{100,3},{3,100},
        {127,129},{255,2},{256,256},{1,1000},{1000,1}
    };
    const int nsizes = (int)(sizeof sizes / sizeof sizes[0]);
    for (int s = 0; s < nsizes; s++)
        for (int ch = 3; ch <= 4; ch++)
            for (int st = 0; st < 7; st++) {
                snprintf(nm, sizeof nm, "w_img_%dx%d_c%d_s%d.qoi", sizes[s][0], sizes[s][1], ch, st);
                styled(nm, sizes[s][0], sizes[s][1], ch, (s + st) & 1, st, 0, NULL);
            }

    /* ---- valid: random sizes ---- */
    for (int i = 0; i < 200; i++) {
        int w = 1 + (int)rnd(300), h = 1 + (int)rnd(300);
        if (rnd(4) == 0) w = 1 + (int)rnd(4);
        if (rnd(4) == 0) h = 1 + (int)rnd(4);
        snprintf(nm, sizeof nm, "w_rnd_%03d.qoi", i);
        /* One draw per statement: C leaves the order of function arguments unspecified, so draws inside
           one call's arguments made the corpus depend on the compiler (gcc on x86-64 differed). */
        int ch = 3 + (int)rnd(2);
        int cs = (int)rnd(2);
        int style = (int)rnd(7);
        styled(nm, w, h, ch, cs, style, 0, NULL);
    }

    /* ---- valid: exact run lengths ---- */
    {
        static int lens[100]; int nl = 0;
        for (int L = 1; L <= 64; L++) lens[nl++] = L;
        for (int L = 120; L <= 130; L++) lens[nl++] = L;
        for (int L = 185; L <= 190; L++) lens[nl++] = L;
        lens[nl++] = 1000;
        for (int i = 0; i < nl; i++) {
            int L = lens[i];
            for (int toend = 0; toend <= 1; toend++) {
                int w = 1 + L + (toend ? 0 : 1);
                unsigned char *img = (unsigned char *)malloc((size_t)w * 4);
                for (int x = 0; x < w; x++) {
                    unsigned char *p = img + (size_t)x * 4;
                    if (x == 0)            { p[0] = 9;   p[1] = 99;  p[2] = 199; p[3] = 255; }
                    else if (x <= L)       { p[0] = 250; p[1] = 3;   p[2] = 77;  p[3] = 128; }
                    else                   { p[0] = 1;   p[1] = 2;   p[2] = 3;   p[3] = 255; }
                }
                int ch = 3 + (i & 1);
                if (ch == 3) for (int x = 0; x < w; x++) memmove(img + x * 3, img + x * 4, 3);
                /* lay the same pixels out as a 2-row image too, so the run crosses a row end */
                int rows = (w % 2 == 0 && w >= 4) ? 2 : 1;
                unsigned char *enc = encode_img(img, w / rows, rows, ch, 0, &n);
                snprintf(nm, sizeof nm, "w_run_%04d_%s_c%d.qoi", L, toend ? "end" : "mid", ch);
                wr("valid", nm, enc, (size_t)n);
                free(enc); free(img);
            }
        }
    }

    /* ---- valid: larger images ---- */
    styled("w_big_1024x1024_c4_mixed.qoi",  1024, 1024, 4, 0, 6, 0, NULL);
    styled("w_big_1024x1024_c3_noise.qoi",  1024, 1024, 3, 1, 0, 0, NULL);
    styled("w_big_2048x2048_c4_smooth.qoi", 2048, 2048, 4, 0, 1, 0, NULL);
    styled("w_big_4000x3_c3_runs.qoi",      4000,    3, 3, 0, 3, 0, NULL);
    styled("w_big_3x4000_c4_palette.qoi",      3, 4000, 4, 1, 2, 0, NULL);

    /* ---- hostile: hand-made op streams ---- */
    n = hdr(b, 64, 1, 3, 0);
    for (int i = 0; i < 64; i++) b[n++] = (unsigned char)(0x40 | i);
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "w_ops_diff_all.qoi", b, (size_t)n);

    for (int part = 0; part < 4; part++) {          /* 64 LUMA b1 x 256 b2, in 4 files */
        n = hdr(b, 64, 64, 4, 0);
        for (int i = 0; i < 64 * 64; i++) {
            int b2 = (part * 64 + i / 64) & 0xff;
            b[n++] = (unsigned char)(0x80 | (i & 63));
            b[n++] = (unsigned char)b2;
        }
        memcpy(b + n, PAD, 8); n += 8;
        snprintf(nm, sizeof nm, "w_ops_luma_all_%d.qoi", part);
        wr("hostile", nm, b, (size_t)n);
    }

    n = hdr(b, 64, 1, 4, 0);                        /* INDEX on a zeroed table */
    for (int i = 0; i < 64; i++) b[n++] = (unsigned char)i;
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "w_ops_index_empty.qoi", b, (size_t)n);

    n = hdr(b, 64 + 64 * 2, 1, 4, 0);               /* fill slots with RGBA, then read each */
    for (int i = 0; i < 64; i++) {
        b[n++] = 0xff; b[n++] = (unsigned char)rnd(256); b[n++] = (unsigned char)rnd(256);
        b[n++] = (unsigned char)rnd(256); b[n++] = (unsigned char)rnd(256);
    }
    for (int r2 = 0; r2 < 2; r2++)
        for (int i = 0; i < 64; i++) b[n++] = (unsigned char)((i * 37 + r2) & 63);
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "w_ops_index_filled.qoi", b, (size_t)n);

    n = hdr(b, 1 + 62 * 63 / 2 + 62, 1, 3, 0);          /* every RUN byte 0xc0..0xfd */
    b[n++] = 0xfe; b[n++] = 1; b[n++] = 2; b[n++] = 3;
    for (int i = 0; i < 62; i++) { b[n++] = (unsigned char)(0xc0 | i); b[n++] = 0x41 | ((i & 3) << 2); }
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "w_ops_run_all.qoi", b, (size_t)n);

    /* ---- hostile: truncation at every offset, bit flips, byte overwrites ---- */
    {
        struct { int w, h, ch, st; } bases[] = {
            { 9, 7, 4, 6 }, { 13, 5, 3, 1 }, { 40, 3, 4, 3 }, { 6, 6, 4, 0 }, { 30, 30, 3, 2 }
        };
        for (int bi = 0; bi < (int)(sizeof bases / sizeof bases[0]); bi++) {
            int len = 0;
            snprintf(nm, sizeof nm, "w_base_%d.qoi", bi);
            unsigned char *enc = styled(nm, bases[bi].w, bases[bi].h, bases[bi].ch,
                                        bi & 1, bases[bi].st, 1, &len);
            int full = len;
            int sweep = len > 1200 ? 1200 : len;   /* cap the cut sweep per base */
            for (int cut = 0; cut < sweep; cut++) {
                snprintf(nm, sizeof nm, "w_trunc_%d_%04d.qoi", bi, cut);
                wr("hostile", nm, enc, (size_t)cut);
                if (cut >= 14 && cut % 3 == 0) {   /* cut + fresh end marker */
                    memcpy(b, enc, (size_t)cut); memcpy(b + cut, PAD, 8);
                    snprintf(nm, sizeof nm, "w_trunc_%d_%04d_pad.qoi", bi, cut);
                    wr("hostile", nm, b, (size_t)cut + 8);
                }
            }
            for (int k = 0; k < 300; k++) {   /* all 112 header bits, then seeded offsets */
                memcpy(b, enc, (size_t)full);
                int off = k < 14 * 8 ? k / 8 : (int)rnd((unsigned)full);
                int bit = k < 14 * 8 ? k % 8 : (int)rnd(8);
                b[off] ^= (unsigned char)(1u << bit);
                snprintf(nm, sizeof nm, "w_flip_%d_%03d.qoi", bi, k);
                wr("hostile", nm, b, (size_t)full);
            }
            for (int k = 0; k < 60; k++) {
                memcpy(b, enc, (size_t)full);
                int cnt = 1 + (int)rnd(4);
                for (int j = 0; j < cnt; j++) {
                    int off = 14 + (int)rnd((unsigned)(full - 14));
                    static const unsigned char op[] = { 0xfe, 0xff, 0xc0, 0xfd, 0x00, 0x3f, 0x80, 0xbf, 0x40 };
                    b[off] = rnd(2) ? op[rnd(9)] : (unsigned char)rnd(256);
                }
                snprintf(nm, sizeof nm, "w_flip_%d_byte_%03d.qoi", bi, k);
                wr("hostile", nm, b, (size_t)full);
            }
            free(enc);
        }
    }

    /* ---- hostile: valid header + random chunk stream ---- */
    for (int i = 0; i < 300; i++) {
        unsigned w = 1 + rnd(64), h = 1 + rnd(64);
        unsigned char ch = (unsigned char)(3 + rnd(2));   /* one draw per statement, as above */
        unsigned char cs = (unsigned char)rnd(2);
        n = hdr(b, w, h, ch, cs);
        int body = (int)rnd(i < 150 ? 64 : 2000);
        for (int j = 0; j < body; j++) b[n++] = (unsigned char)rnd(256);
        if (rnd(3)) { memcpy(b + n, PAD, 8); n += 8; }
        snprintf(nm, sizeof nm, "w_stream_%03d.qoi", i);
        wr("hostile", nm, b, (size_t)n);
    }

    /* ---- hostile: header sweeps ---- */
    for (int c = 0; c < 256; c++) {
        if (!(c <= 9 || c == 127 || c == 128 || c >= 252)) continue;
        n = hdr(b, 3, 2, (unsigned char)c, 0);
        for (int j = 0; j < 6; j++) { b[n++] = 0xfe; b[n++] = (unsigned char)j; b[n++] = 7; b[n++] = 9; }
        memcpy(b + n, PAD, 8); n += 8;
        snprintf(nm, sizeof nm, "w_hdr_chan_%03d.qoi", c);
        wr("hostile", nm, b, (size_t)n);
    }
    for (int c = 0; c < 256; c++) {
        if (!(c <= 5 || c == 127 || c == 128 || c >= 254)) continue;
        n = hdr(b, 3, 2, 4, (unsigned char)c);
        for (int j = 0; j < 6; j++) { b[n++] = 0xfe; b[n++] = (unsigned char)j; b[n++] = 7; b[n++] = 9; }
        memcpy(b + n, PAD, 8); n += 8;
        snprintf(nm, sizeof nm, "w_hdr_cspace_%03d.qoi", c);
        wr("hostile", nm, b, (size_t)n);
    }
    for (int k = 0; k < 4 * 8; k++) {
        n = hdr(b, 2, 2, 3, 0);
        b[k / 8] ^= (unsigned char)(1u << (k % 8));
        b[n++] = 0xfe; b[n++] = 5; b[n++] = 6; b[n++] = 7;
        memcpy(b + n, PAD, 8); n += 8;
        snprintf(nm, sizeof nm, "w_hdr_magic_%02d.qoi", k);
        wr("hostile", nm, b, (size_t)n);
    }
    {
        /* {w, h}: at / just past the cap (rejected by the reference's div-form
         * test), high-bit and all-ones dimensions, and two accepted near-cap
         * headers (decoded with a 1-chunk stream; the rest repeats the pixel). */
        static const unsigned dims[][2] = {
            { 20000u, 20000u }, { 1u, 400000000u }, { 400000000u, 1u }, { 2u, 200000000u },
            { 3u, 133333333u }, { 7u, 57142857u }, { 65536u, 65536u }, { 0x80000000u, 1u },
            { 1u, 0x80000000u }, { 0xffffffffu, 1u }, { 1u, 0xffffffffu }, { 0x10000u, 0x10000u },
            { 0xffffu, 0xffffu }, { 200000000u, 2u }, { 1u, 0u }, { 0u, 1u }, { 0u, 0u },
            { 20000u, 19999u }, { 1u, 399999999u },
        };
        for (int i = 0; i < (int)(sizeof dims / sizeof dims[0]); i++) {
            n = hdr(b, dims[i][0], dims[i][1], (unsigned char)(i == 18 ? 4 : 3), 0);
            b[n++] = 0xfe; b[n++] = 0x12; b[n++] = 0x34; b[n++] = 0x56;
            memcpy(b + n, PAD, 8); n += 8;
            snprintf(nm, sizeof nm, "w_hdr_dim_%ux%u.qoi", dims[i][0], dims[i][1]);
            wr("hostile", nm, b, (size_t)n);
        }
        /* a large accepted image that is cheap to store: 4096x4096, tiny stream */
        n = hdr(b, 4096, 4096, 4, 1);
        b[n++] = 0xff; b[n++] = 1; b[n++] = 2; b[n++] = 3; b[n++] = 4; b[n++] = 0xfd; b[n++] = 0x55;
        memcpy(b + n, PAD, 8); n += 8;
        wr("hostile", "w_hdr_dim_4096x4096_short.qoi", b, (size_t)n);
    }

    /* ---- hostile: tails ---- */
    {
        int len = 0;
        unsigned char *enc = styled("w_base_tail.qoi", 17, 11, 4, 0, 6, 1, &len);
        /* trailing data after the last pixel, before the end marker */
        memcpy(b, enc, (size_t)(len - 8)); n = len - 8;
        for (int j = 0; j < 500; j++) b[n++] = (unsigned char)rnd(256);
        memcpy(b + n, PAD, 8); n += 8;
        wr("hostile", "w_tail_trailing_data.qoi", b, (size_t)n);
        /* end marker planted at several points mid-stream, stream continues */
        for (int at = 14; at < len - 8; at += (len - 22) / 6 + 1) {
            memcpy(b, enc, (size_t)at); memcpy(b + at, PAD, 8);
            memcpy(b + at + 8, enc + at, (size_t)(len - at));
            snprintf(nm, sizeof nm, "w_tail_early_marker_%04d.qoi", at);
            wr("hostile", nm, b, (size_t)len + 8);
        }
        /* padding missing entirely, and each short padding length */
        for (int keep = 0; keep < 8; keep++) {
            snprintf(nm, sizeof nm, "w_tail_pad_%d.qoi", keep);
            wr("hostile", nm, enc, (size_t)(len - 8 + keep));
        }
        /* padding bytes wrong (not 00..01) */
        memcpy(b, enc, (size_t)len);
        memset(b + len - 8, 0xff, 8);
        wr("hostile", "w_tail_pad_ff.qoi", b, (size_t)len);
        free(enc);
    }

    free(b);
}

int main(int argc, char **argv) {
    snprintf(g_dir, sizeof g_dir, "%s", argc > 1 ? argv[1] : "corpus");

    /* ---- valid (roundtrip-encoded) ---- */
    gen_valid("gradient_rgb.qoi",  16, 16, 3, 0);
    gen_valid("gradient_rgba.qoi", 16, 16, 4, 0);
    gen_valid("solid_rle.qoi",     32, 32, 3, 1);
    gen_valid("indexed_rgba.qoi",  20, 20, 4, 2);
    gen_valid("tiny.qoi",           1,  1, 3, 0);

    /* ---- hostile (hand-crafted) ---- */
    unsigned char b[256];
    int n;

    /* size below the 22-byte floor */
    hdr(b, 4, 4, 3, 0);
    wr("hostile", "trunc_header.qoi", b, 10);

    /* header claims 8x8 but the chunk stream ends almost immediately */
    n = hdr(b, 8, 8, 3, 0);
    b[n++] = 0xfe; b[n++] = 1; b[n++] = 2; b[n++] = 3;
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "trunc_stream.qoi", b, (size_t)n);

    /* valid-length stream (>=22 bytes) but no trailing 00..01 end marker */
    n = hdr(b, 2, 2, 3, 0);
    for (int i = 0; i < 4; i++) { b[n++] = 0xfe; b[n++] = (unsigned char)(i*10);
                                  b[n++] = (unsigned char)(i*10+1); b[n++] = (unsigned char)(i*10+2); }
    wr("hostile", "no_padding.qoi", b, (size_t)n);

    /* width*height overflow attempt */
    n = hdr(b, 0xffffffffu, 0xffffffffu, 3, 0);
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "dim_overflow.qoi", b, (size_t)n);

    /* zero dimensions */
    n = hdr(b, 0, 4, 3, 0); memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "dim_zero_w.qoi", b, (size_t)n);
    n = hdr(b, 4, 0, 3, 0); memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "dim_zero_h.qoi", b, (size_t)n);

    /* invalid channel counts */
    {
        static const unsigned char badc[] = { 0, 1, 2, 5, 255 };
        for (size_t i = 0; i < sizeof badc; i++) {
            char nm[64];
            snprintf(nm, sizeof nm, "chan_bad_%u.qoi", (unsigned)badc[i]);
            n = hdr(b, 4, 4, badc[i], 0); memcpy(b + n, PAD, 8); n += 8;
            wr("hostile", nm, b, (size_t)n);
        }
    }

    /* invalid colorspace / magic */
    n = hdr(b, 4, 4, 3, 2); memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "colorspace_bad.qoi", b, (size_t)n);
    n = hdr(b, 4, 4, 3, 0); b[0] = 'x'; memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "magic_bad.qoi", b, (size_t)n);

    /* max-count RUN on a 1-pixel image */
    n = hdr(b, 1, 1, 3, 0); b[n++] = 0xc0 | 0x3f; memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "run_overrun.qoi", b, (size_t)n);

    /* RGBA opcode as the last byte before chunks_len (max +3 read overshoot) */
    n = hdr(b, 2, 1, 4, 0);
    b[n++] = 0xff; b[n++] = 1; b[n++] = 2; b[n++] = 3; b[n++] = 4;
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "rgba_at_edge.qoi", b, (size_t)n);

    /* LUMA opcode at the edge (+1 read overshoot) */
    n = hdr(b, 2, 1, 3, 0);
    b[n++] = 0x80 | 0x20; b[n++] = 0x88;
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "luma_at_edge.qoi", b, (size_t)n);

    /* one of every opcode in a small image */
    n = hdr(b, 8, 1, 4, 0);
    b[n++] = 0xfe; b[n++] = 10; b[n++] = 20; b[n++] = 30;          /* RGB   */
    b[n++] = 0xff; b[n++] = 40; b[n++] = 50; b[n++] = 60; b[n++] = 70; /* RGBA */
    b[n++] = 0x40 | 0x2d;                                          /* DIFF  */
    b[n++] = 0x80 | 0x10; b[n++] = 0x83;                           /* LUMA  */
    b[n++] = 0x00;                                                 /* INDEX */
    b[n++] = 0xc0 | 0x01;                                          /* RUN   */
    memcpy(b + n, PAD, 8); n += 8;
    wr("hostile", "all_ops.qoi", b, (size_t)n);

    gen_widened();

    printf("corpus generated under %s\n", g_dir);
    return 0;
}
