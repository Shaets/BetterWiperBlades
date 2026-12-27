/* BetterWiperBlades, created by Sheets and Claude. MIT License: see LICENSE. */
#include "shader_edit.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../third_party/libdeflate/libdeflate.h"

unsigned char g_steps[STEPS][SHADER_SIZE];
static int g_ready;

/* The digest in the game shader's own header: how it's recognised. A different build's shader won't match, and is then
 * left alone. */
const unsigned char SHADER_DIGEST[16] = {0xb6, 0x34, 0x54, 0x49, 0xee, 0xc7, 0x8b, 0x6c,
                                         0xb3, 0x7b, 0xb0, 0xfb, 0xaa, 0x45, 0xe4, 0x38};

#define PACKED_AT 0x4fc  /* where the zlib-compressed code starts in the container */
#define PACKED_SIZE 2873 /* its length: ours has to come out exactly as long */
#define CODE_SIZE 11551  /* unpacked */

/* CRC-32 of the unpacked result at each step. A step that doesn't come out exactly as tested is never used. */
static const uint32_t STEP_CRC[STEPS] = {0xcd7c9bb4, 0x02117f47, 0x2cbb7ded, 0x6e2c5eff, 0x76f1900e, 0xec9a60de,
                                         0xa3a0bd49, 0xecb4f513, 0xc2134c00, 0x66667269, 0xaab7d7b3};

/* ---- the container's digest: MD5 with its own padding ---- */
static const uint32_t MD5_K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
static void md5_block(uint32_t s[4], const unsigned char* p) {
    static const unsigned char R[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
    uint32_t m[16], a = s[0], b = s[1], c = s[2], d = s[3];
    memcpy(m, p, 64);
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g, r = R[(i / 16) * 4 + i % 4];
        if (i < 16)
            f = (b & c) | (~b & d), g = i;
        else if (i < 32)
            f = (d & b) | (~d & c), g = (5 * i + 1) % 16;
        else if (i < 48)
            f = b ^ c ^ d, g = (3 * i + 5) % 16;
        else
            f = c ^ (b | ~d), g = (7 * i) % 16;
        f += a + MD5_K[i] + m[g];
        a = d, d = c, c = b;
        b += (f << r) | (f >> (32 - r));
    }
    s[0] += a, s[1] += b, s[2] += c, s[3] += d;
}

static void container_digest(const unsigned char* container, unsigned char out[16]) {
    const unsigned char* p = container + 20;
    size_t n = SHADER_SIZE - 20, full = n / 64 * 64, rest = n - full;
    uint32_t s[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476}, bits = (uint32_t)n * 8, end = (uint32_t)n * 2 | 1;
    unsigned char t[128] = {0};
    for (size_t i = 0; i < full; i += 64) md5_block(s, p + i);
    if (rest >= 56) {
        memcpy(t, p + full, rest);
        t[rest] = 0x80;
        memcpy(t + 64, &bits, 4);
        memcpy(t + 124, &end, 4);
        md5_block(s, t);
        md5_block(s, t + 64);
    } else {
        memcpy(t, &bits, 4);
        memcpy(t + 4, p + full, rest);
        t[4 + rest] = 0x80;
        memcpy(t + 60, &end, 4);
        md5_block(s, t);
    }
    memcpy(out, s, 16);
}

/* ---- the edits ---- */
static void put32(unsigned char* p, uint32_t v) {
    memcpy(p, &v, 4);
}
static void putf(unsigned char* p, double v) {
    float f = (float)v;
    memcpy(p, &f, 4);
}
/* v_mul_f32 vN, strength, vN */
static void scale(unsigned char* p, uint32_t reg, double strength) {
    put32(p, 7u << 25 | reg << 17 | reg << 9 | 0xff);
    putf(p + 4, strength);
}

static void edit(unsigned char* code, int step) {
    if (step == 0) { /* every pixel takes the shader's own way out for "nothing here" */
        put32(code + 0xf70, 0xBE8A0480);
        code[0xf76] = 0x82;
        return;
    }
    double s = step / 10.0;
    /* the four streak amounts, each times the strength, and the level below which the shader calls the glass clean */
    putf(code + 0x1288, 3 * s);
    putf(code + 0x1294, 3 * s);
    memmove(code + 0x12d0, code + 0x12d4, 12); /* two instructions that do nothing here make room for one of ours */
    memmove(code + 0x12dc, code + 0x12e4, 0x6c);
    scale(code + 0x1348, 8, s);
    putf(code + 0x135c, 0.067 * s);
    scale(code + 0x1484, 15, s);
}

/* ---- back into a container of the same size ---- */
/* Fills the gap in front of the compressed data with empty blocks, which unpack to nothing: 5 or 6 bytes each. */
static int fill(unsigned char* p, int gap) {
    static const unsigned char five[5] = {0, 0, 0, 0xff, 0xff}, six[6] = {2, 0, 0, 0, 0xff, 0xff};
    for (int b = 0; b < 5 && 6 * b <= gap; b++) {
        if ((gap - 6 * b) % 5) continue;
        for (int i = 0; i < b; i++, p += 6) memcpy(p, six, 6);
        for (int i = 0; i < (gap - 6 * b) / 5; i++, p += 5) memcpy(p, five, 5);
        return 1;
    }
    return 0;
}

static int pack(unsigned char* out, const unsigned char* code) {
    unsigned char raw[PACKED_SIZE];
    for (int level = 12; level >= 5; level--) {
        struct libdeflate_compressor* c = libdeflate_alloc_compressor(level);
        if (!c) return 0;
        size_t n = libdeflate_deflate_compress(c, code, CODE_SIZE, raw, PACKED_SIZE - 6);
        libdeflate_free_compressor(c);
        if (!n || !fill(out + 2, PACKED_SIZE - 6 - (int)n)) continue;
        out[0] = 0x78, out[1] = 0x9c;
        memcpy(out + PACKED_SIZE - 4 - n, raw, n);
        uint32_t a = libdeflate_adler32(1, code, CODE_SIZE);
        for (int i = 0; i < 4; i++) out[PACKED_SIZE - 4 + i] = (unsigned char)(a >> (24 - 8 * i));
        return 1;
    }
    return 0;
}

static int unpack(const unsigned char* container, unsigned char* code) {
    struct libdeflate_decompressor* d = libdeflate_alloc_decompressor();
    size_t n = 0;
    int ok = d &&
             libdeflate_deflate_decompress(d, container + PACKED_AT + 2, PACKED_SIZE - 6, code, CODE_SIZE, &n) ==
                 LIBDEFLATE_SUCCESS &&
             n == CODE_SIZE;
    if (d) libdeflate_free_decompressor(d);
    return ok;
}

int shader_edit_prepare(const unsigned char* game) {
    unsigned char digest[16];
    if (g_ready) return 1;
    container_digest(game, digest);
    if (memcmp(digest, SHADER_DIGEST, 16) || memcmp(game + 4, SHADER_DIGEST, 16)) return 0;
    unsigned char *code = malloc(CODE_SIZE), *check = malloc(CODE_SIZE);
    int ok = code && check;
    for (int s = 0; ok && s < STEPS; s++) {
        unsigned char* to = g_steps[s];
        memcpy(to, game, SHADER_SIZE);
        ok = unpack(game, code);
        if (!ok || s == OWN) continue;
        edit(code, s);
        ok = libdeflate_crc32(0, code, CODE_SIZE) == STEP_CRC[s] && pack(to + PACKED_AT, code) && unpack(to, check) &&
             !memcmp(code, check, CODE_SIZE);
        if (ok) container_digest(to, to + 4);
    }
    free(code);
    free(check);
    return g_ready = ok;
}

int shader_edit_known(const unsigned char* h) {
    if (memcmp(h, "DXBC", 4)) return 0;
    if (!memcmp(h + 4, SHADER_DIGEST, 16)) return 1;
    for (int s = 0; g_ready && s < OWN; s++)
        if (!memcmp(h + 4, g_steps[s] + 4, 16)) return 1;
    return 0;
}
