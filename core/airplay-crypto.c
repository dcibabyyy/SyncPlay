/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See airplay-crypto.h. Written for SyncPlay from RFC 8439, RFC 7748,
 * RFC 8032 and RFC 5869, 2026; field and scalar arithmetic laid out as in
 * TweetNaCl (public domain). */
#include "airplay-crypto.h"

#include <string.h>

#include <openssl/evp.h>

/* ---- ChaCha20 (RFC 8439 2.3, 2.4) ---- */

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

#define ROTL32(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define QUARTER(a, b, c, d)                                                                    \
    do {                                                                                       \
        a += b; d ^= a; d = ROTL32(d, 16);                                                     \
        c += d; b ^= c; b = ROTL32(b, 12);                                                     \
        a += b; d ^= a; d = ROTL32(d, 8);                                                      \
        c += d; b ^= c; b = ROTL32(b, 7);                                                      \
    } while (0)

static void chacha20_block(const uint8_t key[32], const uint8_t nonce[12], uint32_t counter,
                           uint8_t out[64])
{
    uint32_t s[16], x[16];
    int i;

    s[0] = 0x61707865;
    s[1] = 0x3320646e;
    s[2] = 0x79622d32;
    s[3] = 0x6b206574;
    for (i = 0; i < 8; i++)
        s[4 + i] = le32(key + 4 * i);
    s[12] = counter;
    s[13] = le32(nonce);
    s[14] = le32(nonce + 4);
    s[15] = le32(nonce + 8);
    memcpy(x, s, sizeof(x));
    for (i = 0; i < 10; i++) {
        QUARTER(x[0], x[4], x[8], x[12]);
        QUARTER(x[1], x[5], x[9], x[13]);
        QUARTER(x[2], x[6], x[10], x[14]);
        QUARTER(x[3], x[7], x[11], x[15]);
        QUARTER(x[0], x[5], x[10], x[15]);
        QUARTER(x[1], x[6], x[11], x[12]);
        QUARTER(x[2], x[7], x[8], x[13]);
        QUARTER(x[3], x[4], x[9], x[14]);
    }
    for (i = 0; i < 16; i++)
        put_le32(out + 4 * i, x[i] + s[i]);
}

void syncplay_chacha20(const uint8_t key[32], const uint8_t nonce[12], uint32_t counter,
                       const uint8_t *in, size_t size, uint8_t *out)
{
    uint8_t block[64];
    size_t i, n;

    while (size > 0) {
        chacha20_block(key, nonce, counter++, block);
        n = size < 64 ? size : 64;
        for (i = 0; i < n; i++)
            out[i] = (uint8_t)(in[i] ^ block[i]);
        in += n;
        out += n;
        size -= n;
    }
    memset(block, 0, sizeof(block));
}

/* ---- Poly1305 (RFC 8439 2.5), 26-bit limbs ---- */

struct poly1305 {
    uint32_t r[5], h[5], pad[4];
    uint8_t buffer[16];
    size_t buffered;
};

static void poly1305_init(struct poly1305 *p, const uint8_t key[32])
{
    p->r[0] = le32(key) & 0x3ffffff;
    p->r[1] = (le32(key + 3) >> 2) & 0x3ffff03;
    p->r[2] = (le32(key + 6) >> 4) & 0x3ffc0ff;
    p->r[3] = (le32(key + 9) >> 6) & 0x3f03fff;
    p->r[4] = (le32(key + 12) >> 8) & 0x00fffff;
    memset(p->h, 0, sizeof(p->h));
    p->pad[0] = le32(key + 16);
    p->pad[1] = le32(key + 20);
    p->pad[2] = le32(key + 24);
    p->pad[3] = le32(key + 28);
    p->buffered = 0;
}

static void poly1305_block(struct poly1305 *p, const uint8_t m[16], uint32_t hibit)
{
    const uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
    const uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4], c;
    uint64_t d0, d1, d2, d3, d4;

    h0 += le32(m) & 0x3ffffff;
    h1 += (le32(m + 3) >> 2) & 0x3ffffff;
    h2 += (le32(m + 6) >> 4) & 0x3ffffff;
    h3 += (le32(m + 9) >> 6) & 0x3ffffff;
    h4 += (le32(m + 12) >> 8) | hibit;
    d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 +
         (uint64_t)h4 * s1;
    d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 +
         (uint64_t)h4 * s2;
    d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 +
         (uint64_t)h4 * s3;
    d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 +
         (uint64_t)h4 * s4;
    d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 +
         (uint64_t)h4 * r0;
    c = (uint32_t)(d0 >> 26);
    h0 = (uint32_t)d0 & 0x3ffffff;
    d1 += c;
    c = (uint32_t)(d1 >> 26);
    h1 = (uint32_t)d1 & 0x3ffffff;
    d2 += c;
    c = (uint32_t)(d2 >> 26);
    h2 = (uint32_t)d2 & 0x3ffffff;
    d3 += c;
    c = (uint32_t)(d3 >> 26);
    h3 = (uint32_t)d3 & 0x3ffffff;
    d4 += c;
    c = (uint32_t)(d4 >> 26);
    h4 = (uint32_t)d4 & 0x3ffffff;
    h0 += c * 5;
    c = h0 >> 26;
    h0 &= 0x3ffffff;
    h1 += c;
    p->h[0] = h0;
    p->h[1] = h1;
    p->h[2] = h2;
    p->h[3] = h3;
    p->h[4] = h4;
}

static void poly1305_update(struct poly1305 *p, const uint8_t *m, size_t size)
{
    while (size > 0) {
        if (p->buffered == 0 && size >= 16) {
            poly1305_block(p, m, 1u << 24);
            m += 16;
            size -= 16;
            continue;
        }
        p->buffer[p->buffered++] = *m++;
        size--;
        if (p->buffered == 16) {
            poly1305_block(p, p->buffer, 1u << 24);
            p->buffered = 0;
        }
    }
}

static void poly1305_finish(struct poly1305 *p, uint8_t tag[16])
{
    uint32_t h0, h1, h2, h3, h4, g0, g1, g2, g3, g4, c, mask;
    uint64_t f;

    if (p->buffered > 0) {
        p->buffer[p->buffered] = 1;
        memset(p->buffer + p->buffered + 1, 0, 15 - p->buffered);
        poly1305_block(p, p->buffer, 0);
    }
    h0 = p->h[0];
    h1 = p->h[1];
    h2 = p->h[2];
    h3 = p->h[3];
    h4 = p->h[4];
    c = h1 >> 26;
    h1 &= 0x3ffffff;
    h2 += c;
    c = h2 >> 26;
    h2 &= 0x3ffffff;
    h3 += c;
    c = h3 >> 26;
    h3 &= 0x3ffffff;
    h4 += c;
    c = h4 >> 26;
    h4 &= 0x3ffffff;
    h0 += c * 5;
    c = h0 >> 26;
    h0 &= 0x3ffffff;
    h1 += c;
    /* h - p, kept when h >= p. */
    g0 = h0 + 5;
    c = g0 >> 26;
    g0 &= 0x3ffffff;
    g1 = h1 + c;
    c = g1 >> 26;
    g1 &= 0x3ffffff;
    g2 = h2 + c;
    c = g2 >> 26;
    g2 &= 0x3ffffff;
    g3 = h3 + c;
    c = g3 >> 26;
    g3 &= 0x3ffffff;
    g4 = h4 + c - (1u << 26);
    mask = (g4 >> 31) - 1; /* all ones when g4 did not underflow */
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);
    h0 = h0 | (h1 << 26);
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);
    f = (uint64_t)h0 + p->pad[0];
    put_le32(tag, (uint32_t)f);
    f = (uint64_t)h1 + p->pad[1] + (f >> 32);
    put_le32(tag + 4, (uint32_t)f);
    f = (uint64_t)h2 + p->pad[2] + (f >> 32);
    put_le32(tag + 8, (uint32_t)f);
    f = (uint64_t)h3 + p->pad[3] + (f >> 32);
    put_le32(tag + 12, (uint32_t)f);
    memset(p, 0, sizeof(*p));
}

void syncplay_poly1305(const uint8_t key[32], const uint8_t *message, size_t size,
                       uint8_t tag[16])
{
    struct poly1305 p;

    poly1305_init(&p, key);
    poly1305_update(&p, message, size);
    poly1305_finish(&p, tag);
}

/* ---- AEAD (RFC 8439 2.8) ---- */

static void aead_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                     size_t aad_size, const uint8_t *ciphertext, size_t size, uint8_t tag[16])
{
    static const uint8_t zeros[16];
    uint8_t block[64], lengths[16];
    struct poly1305 p;

    chacha20_block(key, nonce, 0, block);
    poly1305_init(&p, block);
    poly1305_update(&p, aad, aad_size);
    poly1305_update(&p, zeros, (16 - aad_size % 16) % 16);
    poly1305_update(&p, ciphertext, size);
    poly1305_update(&p, zeros, (16 - size % 16) % 16);
    put_le32(lengths, (uint32_t)aad_size);
    put_le32(lengths + 4, (uint32_t)((uint64_t)aad_size >> 32));
    put_le32(lengths + 8, (uint32_t)size);
    put_le32(lengths + 12, (uint32_t)((uint64_t)size >> 32));
    poly1305_update(&p, lengths, 16);
    poly1305_finish(&p, tag);
    memset(block, 0, sizeof(block));
}

void syncplay_aead_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                        size_t aad_size, const uint8_t *in, size_t size, uint8_t *out,
                        uint8_t tag[16])
{
    syncplay_chacha20(key, nonce, 1, in, size, out);
    aead_tag(key, nonce, aad, aad_size, out, size, tag);
}

int syncplay_aead_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                       size_t aad_size, const uint8_t *in, size_t size, const uint8_t tag[16],
                       uint8_t *out)
{
    uint8_t expected[16];

    aead_tag(key, nonce, aad, aad_size, in, size, expected);
    if (syncplay_crypto_differ(expected, tag, 16)) {
        if (out != in)
            memset(out, 0, size);
        return -1;
    }
    syncplay_chacha20(key, nonce, 1, in, size, out);
    return 0;
}

int syncplay_crypto_differ(const uint8_t *a, const uint8_t *b, size_t size)
{
    unsigned diff = 0;
    size_t i;

    for (i = 0; i < size; i++)
        diff |= (unsigned)(a[i] ^ b[i]);
    return diff != 0;
}

/* ---- SHA-512 and HKDF ---- */

int syncplay_sha512(uint8_t digest[64], const uint8_t *a, size_t a_size, const uint8_t *b,
                    size_t b_size, const uint8_t *c, size_t c_size, const uint8_t *d,
                    size_t d_size)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_create();
    unsigned length = 0;
    int ok;

    if (ctx == NULL)
        return -1;
    ok = EVP_DigestInit_ex(ctx, EVP_sha512(), NULL) == 1 &&
         (a_size == 0 || EVP_DigestUpdate(ctx, a, a_size) == 1) &&
         (b_size == 0 || EVP_DigestUpdate(ctx, b, b_size) == 1) &&
         (c_size == 0 || EVP_DigestUpdate(ctx, c, c_size) == 1) &&
         (d_size == 0 || EVP_DigestUpdate(ctx, d, d_size) == 1) &&
         EVP_DigestFinal_ex(ctx, digest, &length) == 1 && length == 64;
    EVP_MD_CTX_destroy(ctx);
    return ok ? 0 : -1;
}

/* HMAC-SHA512 over two parts (RFC 2104), built on the digest. */
static int hmac_sha512(uint8_t out[64], const uint8_t *key, size_t key_size, const uint8_t *a,
                       size_t a_size, const uint8_t *b, size_t b_size)
{
    uint8_t k[128], pad[128], inner[64];
    size_t i;
    int status;

    memset(k, 0, sizeof(k));
    if (key_size > sizeof(k)) {
        if (syncplay_sha512(k, key, key_size, NULL, 0, NULL, 0, NULL, 0) != 0)
            return -1;
    } else if (key_size > 0) {
        memcpy(k, key, key_size);
    }
    for (i = 0; i < 128; i++)
        pad[i] = (uint8_t)(k[i] ^ 0x36);
    status = syncplay_sha512(inner, pad, 128, a, a_size, b, b_size, NULL, 0);
    for (i = 0; i < 128; i++)
        pad[i] = (uint8_t)(k[i] ^ 0x5c);
    if (status == 0)
        status = syncplay_sha512(out, pad, 128, inner, 64, NULL, 0, NULL, 0);
    memset(k, 0, sizeof(k));
    memset(pad, 0, sizeof(pad));
    memset(inner, 0, sizeof(inner));
    return status;
}

int syncplay_hkdf_sha512(uint8_t *out, size_t size, const uint8_t *key, size_t key_size,
                         const char *salt, const char *info)
{
    uint8_t prk[64], t[64 + 1], block[64];
    size_t done = 0, previous = 0, info_size = strlen(info), n;
    unsigned counter = 1;
    uint8_t joined[256 + 64 + 1];

    if (size > 255 * 64 || info_size > 256 ||
        hmac_sha512(prk, (const uint8_t *)salt, strlen(salt), key, key_size, NULL, 0) != 0)
        return -1;
    while (done < size) {
        /* T(n) = HMAC(PRK, T(n-1) | info | n) */
        memcpy(joined, t, previous);
        memcpy(joined + previous, info, info_size);
        joined[previous + info_size] = (uint8_t)counter++;
        if (hmac_sha512(block, prk, 64, joined, previous + info_size + 1, NULL, 0) != 0)
            return -1;
        n = size - done < 64 ? size - done : 64;
        memcpy(out + done, block, n);
        memcpy(t, block, 64);
        previous = 64;
        done += n;
    }
    memset(prk, 0, sizeof(prk));
    memset(t, 0, sizeof(t));
    memset(block, 0, sizeof(block));
    memset(joined, 0, sizeof(joined));
    return 0;
}

/* ---- Field arithmetic modulo 2^255-19: sixteen 16-bit limbs ---- */

typedef int64_t gf[16];

static const gf gf0 = { 0 };
static const gf gf1 = { 1 };
static const gf k121665 = { 0xdb41, 1 };
static const gf D = { 0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
                      0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203 };
static const gf D2 = { 0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                       0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406 };
static const gf BX = { 0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
                       0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169 };
static const gf BY = { 0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                       0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666 };
static const gf SQRTM1 = { 0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
                           0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83 };

static void set25519(gf r, const gf a)
{
    int i;

    for (i = 0; i < 16; i++)
        r[i] = a[i];
}

static void car25519(gf o)
{
    int i;
    int64_t c;

    for (i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        c = o[i] >> 16;
        if (i < 15)
            o[i + 1] += c - 1;
        else
            o[0] += 38 * (c - 1);
        o[i] -= c * 65536;
    }
}

static void sel25519(gf p, gf q, int b)
{
    int64_t t, c = ~((int64_t)b - 1);
    int i;

    for (i = 0; i < 16; i++) {
        t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack25519(uint8_t *o, const gf n)
{
    int i, j, b;
    gf m, t;

    set25519(t, n);
    car25519(t);
    car25519(t);
    car25519(t);
    for (j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)((t[i] >> 8) & 0xff);
    }
}

static int neq25519(const gf a, const gf b)
{
    uint8_t c[32], d[32];

    pack25519(c, a);
    pack25519(d, b);
    return syncplay_crypto_differ(c, d, 32);
}

static uint8_t par25519(const gf a)
{
    uint8_t d[32];

    pack25519(d, a);
    return d[0] & 1;
}

static void unpack25519(gf o, const uint8_t *n)
{
    int i;

    for (i = 0; i < 16; i++)
        o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void fadd(gf o, const gf a, const gf b)
{
    int i;

    for (i = 0; i < 16; i++)
        o[i] = a[i] + b[i];
}

static void fsub(gf o, const gf a, const gf b)
{
    int i;

    for (i = 0; i < 16; i++)
        o[i] = a[i] - b[i];
}

static void fmul(gf o, const gf a, const gf b)
{
    int64_t t[31];
    int i, j;

    for (i = 0; i < 31; i++)
        t[i] = 0;
    for (i = 0; i < 16; i++)
        for (j = 0; j < 16; j++)
            t[i + j] += a[i] * b[j];
    for (i = 0; i < 15; i++)
        t[i] += 38 * t[i + 16];
    for (i = 0; i < 16; i++)
        o[i] = t[i];
    car25519(o);
    car25519(o);
}

static void fsq(gf o, const gf a)
{
    fmul(o, a, a);
}

static void inv25519(gf o, const gf i)
{
    gf c;
    int a;

    set25519(c, i);
    for (a = 253; a >= 0; a--) {
        fsq(c, c);
        if (a != 2 && a != 4)
            fmul(c, c, i);
    }
    set25519(o, c);
}

static void pow2523(gf o, const gf i)
{
    gf c;
    int a;

    set25519(c, i);
    for (a = 250; a >= 0; a--) {
        fsq(c, c);
        if (a != 1)
            fmul(c, c, i);
    }
    set25519(o, c);
}

/* ---- X25519 (RFC 7748 5) ---- */

int syncplay_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t *base)
{
    static const uint8_t nine[32] = { 9 };
    uint8_t z[32];
    gf x, a, b, c, d, e, f;
    int i, r;
    uint8_t zero = 0;

    memcpy(z, scalar, 32);
    z[31] = (uint8_t)((z[31] & 127) | 64);
    z[0] &= 248;
    unpack25519(x, base != NULL ? base : nine);
    set25519(b, x);
    set25519(a, gf1);
    set25519(d, gf1);
    set25519(c, gf0);
    for (i = 254; i >= 0; i--) {
        r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, r);
        sel25519(c, d, r);
        fadd(e, a, c);
        fsub(a, a, c);
        fadd(c, b, d);
        fsub(b, b, d);
        fsq(d, e);
        fsq(f, a);
        fmul(a, c, a);
        fmul(c, b, e);
        fadd(e, a, c);
        fsub(a, a, c);
        fsq(b, a);
        fsub(c, d, f);
        fmul(a, c, k121665);
        fadd(a, a, d);
        fmul(c, c, a);
        fmul(a, d, f);
        fmul(d, b, x);
        fsq(b, e);
        sel25519(a, b, r);
        sel25519(c, d, r);
    }
    inv25519(c, c);
    fmul(a, a, c);
    pack25519(out, a);
    memset(z, 0, sizeof(z));
    for (i = 0; i < 32; i++)
        zero |= out[i];
    return zero == 0 ? -1 : 0;
}

/* ---- Ed25519 (RFC 8032 5.1), extended coordinates ---- */

static void point_add(gf p[4], gf q[4])
{
    gf a, b, c, d, t, e, f, g, h;

    fsub(a, p[1], p[0]);
    fsub(t, q[1], q[0]);
    fmul(a, a, t);
    fadd(b, p[0], p[1]);
    fadd(t, q[0], q[1]);
    fmul(b, b, t);
    fmul(c, p[3], q[3]);
    fmul(c, c, D2);
    fmul(d, p[2], q[2]);
    fadd(d, d, d);
    fsub(e, b, a);
    fsub(f, d, c);
    fadd(g, d, c);
    fadd(h, b, a);
    fmul(p[0], e, f);
    fmul(p[1], h, g);
    fmul(p[2], g, f);
    fmul(p[3], e, h);
}

static void point_swap(gf p[4], gf q[4], int b)
{
    int i;

    for (i = 0; i < 4; i++)
        sel25519(p[i], q[i], b);
}

static void point_pack(uint8_t r[32], gf p[4])
{
    gf tx, ty, zi;

    inv25519(zi, p[2]);
    fmul(tx, p[0], zi);
    fmul(ty, p[1], zi);
    pack25519(r, ty);
    r[31] ^= (uint8_t)(par25519(tx) << 7);
}

static void scalarmult(gf p[4], gf q[4], const uint8_t s[32])
{
    int i, b;

    set25519(p[0], gf0);
    set25519(p[1], gf1);
    set25519(p[2], gf1);
    set25519(p[3], gf0);
    for (i = 255; i >= 0; i--) {
        b = (s[i / 8] >> (i & 7)) & 1;
        point_swap(p, q, b);
        point_add(q, p);
        point_add(p, p);
        point_swap(p, q, b);
    }
}

static void scalarbase(gf p[4], const uint8_t s[32])
{
    gf q[4];

    set25519(q[0], BX);
    set25519(q[1], BY);
    set25519(q[2], gf1);
    fmul(q[3], BX, BY);
    scalarmult(p, q, s);
}

static const int64_t L[32] = { 0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
                               0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
                               0,    0,    0,    0,    0,    0,    0,    0,
                               0,    0,    0,    0,    0,    0,    0,    0x10 };

/* r = x mod L, x as 64 signed byte-sized limbs. */
static void mod_l(uint8_t r[32], int64_t x[64])
{
    int64_t carry;
    int i, j;

    for (i = 63; i >= 32; i--) {
        carry = 0;
        for (j = i - 32; j < i - 12; j++) {
            x[j] += carry - 16 * x[i] * L[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= carry * 256;
        }
        x[j] += carry;
        x[i] = 0;
    }
    carry = 0;
    for (j = 0; j < 32; j++) {
        x[j] += carry - (x[31] >> 4) * L[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (j = 0; j < 32; j++)
        x[j] -= carry * L[j];
    for (i = 0; i < 32; i++) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}

static void reduce64(uint8_t r[64])
{
    int64_t x[64];
    int i;

    for (i = 0; i < 64; i++)
        x[i] = r[i];
    memset(r, 0, 64);
    mod_l(r, x);
}

/* The clamped secret scalar (first half) and the nonce prefix. */
static int expand_seed(uint8_t d[64], const uint8_t seed[32])
{
    if (syncplay_sha512(d, seed, 32, NULL, 0, NULL, 0, NULL, 0) != 0)
        return -1;
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;
    return 0;
}

int syncplay_ed25519_public(uint8_t public_key[32], const uint8_t seed[32])
{
    uint8_t d[64];
    gf p[4];

    if (expand_seed(d, seed) != 0)
        return -1;
    scalarbase(p, d);
    point_pack(public_key, p);
    memset(d, 0, sizeof(d));
    return 0;
}

int syncplay_ed25519_sign(uint8_t signature[64], const uint8_t seed[32],
                          const uint8_t public_key[32], const uint8_t *message, size_t size)
{
    uint8_t d[64], r[64], h[64];
    int64_t x[64];
    gf p[4];
    int i, j;

    if (expand_seed(d, seed) != 0 ||
        syncplay_sha512(r, d + 32, 32, message, size, NULL, 0, NULL, 0) != 0)
        return -1;
    reduce64(r);
    scalarbase(p, r);
    point_pack(signature, p);
    if (syncplay_sha512(h, signature, 32, public_key, 32, message, size, NULL, 0) != 0)
        return -1;
    reduce64(h);
    for (i = 0; i < 64; i++)
        x[i] = 0;
    for (i = 0; i < 32; i++)
        x[i] = r[i];
    for (i = 0; i < 32; i++)
        for (j = 0; j < 32; j++)
            x[i + j] += (int64_t)h[i] * d[j];
    mod_l(signature + 32, x);
    memset(d, 0, sizeof(d));
    memset(r, 0, sizeof(r));
    return 0;
}

/* Decode a public key as the negated point (RFC 8032 5.1.3). */
static int unpack_negated(gf r[4], const uint8_t p[32])
{
    gf t, chk, num, den, den2, den4, den6;

    set25519(r[2], gf1);
    unpack25519(r[1], p);
    fsq(num, r[1]);
    fmul(den, num, D);
    fsub(num, num, r[2]);
    fadd(den, r[2], den);
    fsq(den2, den);
    fsq(den4, den2);
    fmul(den6, den4, den2);
    fmul(t, den6, num);
    fmul(t, t, den);
    pow2523(t, t);
    fmul(t, t, num);
    fmul(t, t, den);
    fmul(t, t, den);
    fmul(r[0], t, den);
    fsq(chk, r[0]);
    fmul(chk, chk, den);
    if (neq25519(chk, num))
        fmul(r[0], r[0], SQRTM1);
    fsq(chk, r[0]);
    fmul(chk, chk, den);
    if (neq25519(chk, num))
        return -1;
    if (par25519(r[0]) == (p[31] >> 7))
        fsub(r[0], gf0, r[0]);
    fmul(r[3], r[0], r[1]);
    return 0;
}

/* S must be below the group order (RFC 8032 5.1.7, no malleability). */
static int scalar_canonical(const uint8_t s[32])
{
    int i;

    for (i = 31; i >= 0; i--) {
        if (s[i] < L[i])
            return 1;
        if (s[i] > L[i])
            return 0;
    }
    return 0;
}

int syncplay_ed25519_verify(const uint8_t signature[64], const uint8_t public_key[32],
                            const uint8_t *message, size_t size)
{
    uint8_t h[64], t[32];
    gf p[4], q[4];

    if (!scalar_canonical(signature + 32) || unpack_negated(q, public_key) != 0 ||
        syncplay_sha512(h, signature, 32, public_key, 32, message, size, NULL, 0) != 0)
        return -1;
    reduce64(h);
    scalarmult(p, q, h);
    scalarbase(q, signature + 32);
    point_add(p, q);
    point_pack(t, p);
    return syncplay_crypto_differ(signature, t, 32) ? -1 : 0;
}
