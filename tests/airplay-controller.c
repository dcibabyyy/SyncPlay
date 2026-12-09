/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See airplay-controller.h. Host-only (OpenSSL 3). */
#include "airplay-controller.h"

#include <stdio.h>
#include <string.h>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/pkcs7.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

/* RFC 5054 3072-bit group, generator 5. */
static const char group_n[] =
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"
    "020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"
    "4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
    "98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB"
    "9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
    "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF695581718"
    "3995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33"
    "A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
    "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864"
    "D87602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E2"
    "08E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";

/* ---- TLV8 ---- */

static size_t put(uint8_t *out, size_t used, size_t capacity, uint8_t type, const void *value,
                  size_t size)
{
    const uint8_t *v = value;

    do {
        size_t n = size > 255 ? 255 : size;

        if (used + 2 + n > capacity)
            return 0;
        out[used] = type;
        out[used + 1] = (uint8_t)n;
        memcpy(out + used + 2, v, n);
        used += 2 + n;
        v += n;
        size -= n;
    } while (size > 0);
    return used;
}

static long get(const uint8_t *in, size_t size, uint8_t type, uint8_t *value, size_t capacity)
{
    size_t pos = 0, have = 0;
    int found = 0, last = -1;
    unsigned last_size = 0;

    while (pos + 2 <= size && pos + 2 + in[pos + 1] <= size) {
        if (in[pos] == type) {
            if (!(found && last == type && last_size == 255))
                have = 0;
            if (have + in[pos + 1] > capacity)
                return -1;
            memcpy(value + have, in + pos + 2, in[pos + 1]);
            have += in[pos + 1];
            found = 1;
        }
        last = in[pos];
        last_size = in[pos + 1];
        pos += 2 + in[pos + 1];
    }
    return found ? (long)have : -1;
}

int controller_error(const uint8_t *body, size_t size)
{
    uint8_t e;

    return get(body, size, 7, &e, 1) == 1 ? e : 0;
}

/* ---- OpenSSL helpers ---- */

static void sha512(uint8_t out[64], const void *a, size_t an, const void *b, size_t bn,
                   const void *c, size_t cn)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();

    EVP_DigestInit_ex(ctx, EVP_sha512(), NULL);
    EVP_DigestUpdate(ctx, a, an);
    if (bn)
        EVP_DigestUpdate(ctx, b, bn);
    if (cn)
        EVP_DigestUpdate(ctx, c, cn);
    EVP_DigestFinal_ex(ctx, out, NULL);
    EVP_MD_CTX_free(ctx);
}

static void hkdf(uint8_t out[32], const uint8_t *key, size_t key_size, const char *salt,
                 const char *info)
{
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, NULL);
    size_t n = 32;

    EVP_PKEY_derive_init(ctx);
    EVP_PKEY_CTX_set_hkdf_md(ctx, EVP_sha512());
    EVP_PKEY_CTX_set1_hkdf_salt(ctx, (const unsigned char *)salt, (int)strlen(salt));
    EVP_PKEY_CTX_set1_hkdf_key(ctx, key, (int)key_size);
    EVP_PKEY_CTX_add1_hkdf_info(ctx, (const unsigned char *)info, (int)strlen(info));
    if (EVP_PKEY_derive(ctx, out, &n) != 1 || n != 32)
        memset(out, 0, 32);
    EVP_PKEY_CTX_free(ctx);
}

static int aead(int encrypt, const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                size_t aad_size, const uint8_t *in, size_t size, uint8_t *out, uint8_t tag[16])
{
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int len, ok;

    ok = EVP_CipherInit_ex(ctx, EVP_chacha20_poly1305(), NULL, NULL, NULL, encrypt) == 1 &&
         EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
         EVP_CipherInit_ex(ctx, NULL, NULL, key, nonce, encrypt) == 1 &&
         (encrypt || EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, tag) == 1) &&
         (aad_size == 0 || EVP_CipherUpdate(ctx, NULL, &len, aad, (int)aad_size) == 1) &&
         (size == 0 || EVP_CipherUpdate(ctx, out, &len, in, (int)size) == 1) &&
         EVP_CipherFinal_ex(ctx, out + size, &len) == 1 &&
         (!encrypt || EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, 16, tag) == 1);
    EVP_CIPHER_CTX_free(ctx);
    return ok ? 0 : -1;
}

static void label(uint8_t nonce[12], const char *text)
{
    memset(nonce, 0, 12);
    memcpy(nonce + 4, text, 8);
}

static void ed_sign(uint8_t sig[64], const uint8_t seed[32], const uint8_t *m, size_t n)
{
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, 32);
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    size_t len = 64;

    EVP_DigestSignInit(md, NULL, NULL, NULL, key);
    EVP_DigestSign(md, sig, &len, m, n);
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);
}

static int ed_verify(const uint8_t sig[64], const uint8_t pk[32], const uint8_t *m, size_t n)
{
    EVP_PKEY *key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pk, 32);
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    int ok = key != NULL && EVP_DigestVerifyInit(md, NULL, NULL, NULL, key) == 1 &&
             EVP_DigestVerify(md, sig, 64, m, n) == 1;

    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);
    return ok ? 0 : -1;
}

/* ---- Controller ---- */

void controller_init(struct airplay_controller *c, uint8_t seed_byte, const char *code)
{
    EVP_PKEY *key;
    size_t len = 32;

    memset(c, 0, sizeof(*c));
    memset(c->seed, seed_byte, 32);
    key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, c->seed, 32);
    EVP_PKEY_get_raw_public_key(key, c->ltpk, &len);
    EVP_PKEY_free(key);
    snprintf(c->id, sizeof(c->id), "C0FFEE%02X-0000-4000-8000-00000000CAFE", seed_byte);
    c->code = code;
}

size_t controller_setup_m1(struct airplay_controller *c, uint8_t *out, size_t capacity)
{
    static const uint8_t method = 0, state = 1;
    size_t used = put(out, 0, capacity, 0, &method, 1);

    (void)c;
    return used ? put(out, used, capacity, 6, &state, 1) : 0;
}

static void pad(const BIGNUM *v, uint8_t out[384])
{
    memset(out, 0, 384);
    BN_bn2bin(v, out + 384 - BN_num_bytes(v));
}

size_t controller_setup_m3(struct airplay_controller *c, const uint8_t *m2, size_t size,
                           uint8_t *out, size_t capacity)
{
    static const uint8_t state = 3, five = 5;
    uint8_t big_b[384], n_bytes[384], g_pad[384], digest[64], inner[64], hn[64], hg[64], hi[64];
    uint8_t s_bytes[384], proof[64], joined[64 * 3 + 16 + 768];
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *n = NULL, *g = BN_new(), *k = BN_new(), *x = BN_new(), *u = BN_new();
    BIGNUM *a = BN_new(), *big_a = BN_new(), *b = BN_new(), *t = BN_new(), *e = BN_new();
    size_t used = 0, i;
    int s_size;

    if (get(m2, size, 3, big_b, sizeof(big_b)) != 384 || get(m2, size, 2, c->salt, 16) != 16)
        goto done;
    BN_hex2bn(&n, group_n);
    BN_set_word(g, 5);
    pad(n, n_bytes);
    pad(g, g_pad);
    sha512(digest, n_bytes, 384, g_pad, 384, NULL, 0);
    BN_bin2bn(digest, 64, k);
    RAND_bytes(c->a, 32);
    BN_bin2bn(c->a, 32, a);
    BN_mod_exp(big_a, g, a, n, ctx);
    pad(big_a, c->big_a);
    BN_bin2bn(big_b, 384, b);
    sha512(digest, c->big_a, 384, big_b, 384, NULL, 0);
    BN_bin2bn(digest, 64, u);
    {
        char text[80];

        snprintf(text, sizeof(text), "Pair-Setup:%s", c->code);
        sha512(inner, text, strlen(text), NULL, 0, NULL, 0);
    }
    sha512(digest, c->salt, 16, inner, 64, NULL, 0);
    BN_bin2bn(digest, 64, x);
    /* S = (B - k g^x)^(a + u x) */
    BN_mod_exp(t, g, x, n, ctx);
    BN_mod_mul(t, k, t, n, ctx);
    BN_mod_sub(t, b, t, n, ctx);
    BN_mul(e, u, x, ctx);
    BN_add(e, e, a);
    BN_mod_exp(t, t, e, n, ctx);
    s_size = BN_bn2bin(t, s_bytes);
    sha512(c->session_key, s_bytes, (size_t)s_size, NULL, 0, NULL, 0);
    sha512(hn, n_bytes, 384, NULL, 0, NULL, 0);
    sha512(hg, &five, 1, NULL, 0, NULL, 0);
    sha512(hi, "Pair-Setup", 10, NULL, 0, NULL, 0);
    for (i = 0; i < 64; i++)
        joined[i] = (uint8_t)(hn[i] ^ hg[i]);
    memcpy(joined + 64, hi, 64);
    memcpy(joined + 128, c->salt, 16);
    memcpy(joined + 144, c->big_a, 384);
    memcpy(joined + 528, big_b, 384);
    memcpy(joined + 912, c->session_key, 64);
    sha512(proof, joined, 976, NULL, 0, NULL, 0);
    sha512(c->server_proof, c->big_a, 384, proof, 64, c->session_key, 64);
    used = put(out, 0, capacity, 6, &state, 1);
    if (used)
        used = put(out, used, capacity, 3, c->big_a, 384);
    if (used)
        used = put(out, used, capacity, 4, proof, 64);
done:
    BN_CTX_free(ctx);
    BN_free(n);
    BN_free(g);
    BN_free(k);
    BN_free(x);
    BN_free(u);
    BN_free(a);
    BN_free(big_a);
    BN_free(b);
    BN_free(t);
    BN_free(e);
    return used;
}

size_t controller_setup_m5(struct airplay_controller *c, const uint8_t *m4, size_t size,
                           uint8_t *out, size_t capacity)
{
    static const uint8_t state = 5;
    uint8_t proof[64], key[32], sign_key[32], data[32 + 40 + 32], sig[64], sub[200], nonce[12];
    uint8_t sealed[256];
    size_t id_size = strlen(c->id), sub_size, used;

    if (get(m4, size, 4, proof, 64) != 64 || memcmp(proof, c->server_proof, 64) != 0)
        return 0;
    hkdf(sign_key, c->session_key, 64, "Pair-Setup-Controller-Sign-Salt",
         "Pair-Setup-Controller-Sign-Info");
    memcpy(data, sign_key, 32);
    memcpy(data + 32, c->id, id_size);
    memcpy(data + 32 + id_size, c->ltpk, 32);
    ed_sign(sig, c->seed, data, 64 + id_size);
    sub_size = put(sub, 0, sizeof(sub), 1, c->id, id_size);
    sub_size = put(sub, sub_size, sizeof(sub), 3, c->ltpk, 32);
    sub_size = put(sub, sub_size, sizeof(sub), 10, sig, 64);
    hkdf(key, c->session_key, 64, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info");
    label(nonce, "PS-Msg05");
    if (sub_size == 0 || aead(1, key, nonce, NULL, 0, sub, sub_size, sealed, sealed + sub_size))
        return 0;
    used = put(out, 0, capacity, 6, &state, 1);
    return used ? put(out, used, capacity, 5, sealed, sub_size + 16) : 0;
}

int controller_setup_m6(struct airplay_controller *c, const uint8_t *m6, size_t size)
{
    uint8_t sealed[300], sub[300], key[32], sign_key[32], id[64], sig[64], data[200], nonce[12];
    long n = get(m6, size, 5, sealed, sizeof(sealed)), id_size;

    if (n < 16)
        return -1;
    hkdf(key, c->session_key, 64, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info");
    label(nonce, "PS-Msg06");
    if (aead(0, key, nonce, NULL, 0, sealed, (size_t)n - 16, sub, sealed + n - 16) != 0)
        return -1;
    n -= 16;
    id_size = get(sub, (size_t)n, 1, id, sizeof(id));
    if (id_size <= 0 || get(sub, (size_t)n, 3, c->accessory_ltpk, 32) != 32 ||
        get(sub, (size_t)n, 10, sig, 64) != 64)
        return -1;
    hkdf(sign_key, c->session_key, 64, "Pair-Setup-Accessory-Sign-Salt",
         "Pair-Setup-Accessory-Sign-Info");
    memcpy(data, sign_key, 32);
    memcpy(data + 32, id, (size_t)id_size);
    memcpy(data + 32 + id_size, c->accessory_ltpk, 32);
    if (ed_verify(sig, c->accessory_ltpk, data, 64 + (size_t)id_size) != 0)
        return -1;
    memcpy(c->accessory_id, id, (size_t)id_size);
    c->accessory_id[id_size] = '\0';
    c->accessory_known = 1;
    return 0;
}

size_t controller_verify_m1(struct airplay_controller *c, uint8_t *out, size_t capacity)
{
    static const uint8_t state = 1;
    EVP_PKEY *key;
    size_t len = 32, used;

    RAND_bytes(c->ephemeral_secret, 32);
    key = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, c->ephemeral_secret, 32);
    EVP_PKEY_get_raw_public_key(key, c->ephemeral_public, &len);
    EVP_PKEY_free(key);
    used = put(out, 0, capacity, 6, &state, 1);
    return used ? put(out, used, capacity, 3, c->ephemeral_public, 32) : 0;
}

size_t controller_verify_m3(struct airplay_controller *c, const uint8_t *m2, size_t size,
                            uint8_t *out, size_t capacity)
{
    static const uint8_t state = 3;
    uint8_t peer[32], sealed[300], sub[300], id[64], sig[64], data[200], nonce[12];
    EVP_PKEY *mine, *theirs;
    EVP_PKEY_CTX *derive;
    long n, id_size;
    size_t len = 32, sub_size, used, own = strlen(c->id);

    if (!c->accessory_known || get(m2, size, 3, peer, 32) != 32 ||
        (n = get(m2, size, 5, sealed, sizeof(sealed))) < 16)
        return 0;
    mine = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, c->ephemeral_secret, 32);
    theirs = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, peer, 32);
    derive = EVP_PKEY_CTX_new(mine, NULL);
    EVP_PKEY_derive_init(derive);
    EVP_PKEY_derive_set_peer(derive, theirs);
    EVP_PKEY_derive(derive, c->shared, &len);
    EVP_PKEY_CTX_free(derive);
    EVP_PKEY_free(mine);
    EVP_PKEY_free(theirs);
    hkdf(c->verify_key, c->shared, 32, "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info");
    label(nonce, "PV-Msg02");
    if (aead(0, c->verify_key, nonce, NULL, 0, sealed, (size_t)n - 16, sub, sealed + n - 16))
        return 0;
    n -= 16;
    id_size = get(sub, (size_t)n, 1, id, sizeof(id));
    if (id_size <= 0 || get(sub, (size_t)n, 10, sig, 64) != 64)
        return 0;
    memcpy(data, peer, 32);
    memcpy(data + 32, id, (size_t)id_size);
    memcpy(data + 32 + id_size, c->ephemeral_public, 32);
    if (ed_verify(sig, c->accessory_ltpk, data, 64 + (size_t)id_size) != 0)
        return 0;
    memcpy(data, c->ephemeral_public, 32);
    memcpy(data + 32, c->id, own);
    memcpy(data + 32 + own, peer, 32);
    ed_sign(sig, c->seed, data, 64 + own);
    sub_size = put(sub, 0, sizeof(sub), 1, c->id, own);
    sub_size = put(sub, sub_size, sizeof(sub), 10, sig, 64);
    label(nonce, "PV-Msg03");
    if (sub_size == 0 ||
        aead(1, c->verify_key, nonce, NULL, 0, sub, sub_size, sealed, sealed + sub_size))
        return 0;
    used = put(out, 0, capacity, 6, &state, 1);
    return used ? put(out, used, capacity, 5, sealed, sub_size + 16) : 0;
}

int controller_verify_m4(struct airplay_controller *c, const uint8_t *m4, size_t size)
{
    uint8_t state;

    if (get(m4, size, 6, &state, 1) != 1 || state != 4 || controller_error(m4, size) != 0)
        return -1;
    hkdf(c->write_key, c->shared, 32, "Control-Salt", "Control-Write-Encryption-Key");
    hkdf(c->read_key, c->shared, 32, "Control-Salt", "Control-Read-Encryption-Key");
    c->read_counter = c->write_counter = 0;
    return 0;
}

size_t controller_auth_setup_m1(struct airplay_controller *c, uint8_t out[33])
{
    EVP_PKEY *key;
    size_t len = 32;

    RAND_bytes(c->auth_secret, 32);
    key = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, c->auth_secret, 32);
    EVP_PKEY_get_raw_public_key(key, c->auth_public, &len);
    EVP_PKEY_free(key);
    out[0] = 1;
    memcpy(out + 1, c->auth_public, 32);
    return 33;
}

static size_t be32(const uint8_t *p)
{
    return ((size_t)p[0] << 24) | ((size_t)p[1] << 16) | ((size_t)p[2] << 8) | p[3];
}

static void sha(const EVP_MD *md, uint8_t *out, const void *a, size_t an, const void *b,
                size_t bn)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();

    EVP_DigestInit_ex(ctx, md, NULL);
    EVP_DigestUpdate(ctx, a, an);
    EVP_DigestUpdate(ctx, b, bn);
    EVP_DigestFinal_ex(ctx, out, NULL);
    EVP_MD_CTX_free(ctx);
}

int controller_auth_setup_check(struct airplay_controller *c, const uint8_t *response,
                                size_t size, const uint8_t **certificate,
                                size_t *certificate_size)
{
    uint8_t shared[32], key[20], iv[20], signature[64], digest[32], der[80], *cursor = der;
    size_t cert_size, sig_size, len = 32;
    const unsigned char *p;
    EVP_PKEY *mine = NULL, *theirs = NULL, *signer = NULL;
    EVP_PKEY_CTX *ctx = NULL;
    EVP_CIPHER_CTX *aes = NULL;
    PKCS7 *container = NULL;
    ECDSA_SIG *sig = NULL;
    BIGNUM *r = NULL, *s = NULL;
    int out_len, der_size, ok = 0;

    if (size < 40 || (cert_size = be32(response + 32)) > size - 40 ||
        (sig_size = be32(response + 36 + cert_size)) != size - 40 - cert_size || sig_size != 64)
        return -1;
    mine = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, c->auth_secret, 32);
    theirs = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, response, 32);
    ctx = EVP_PKEY_CTX_new(mine, NULL);
    if (ctx == NULL || EVP_PKEY_derive_init(ctx) != 1 || EVP_PKEY_derive_set_peer(ctx, theirs) != 1 ||
        EVP_PKEY_derive(ctx, shared, &len) != 1)
        goto done;
    sha(EVP_sha1(), key, "AES-KEY", 7, shared, 32);
    sha(EVP_sha1(), iv, "AES-IV", 6, shared, 32);
    aes = EVP_CIPHER_CTX_new();
    if (EVP_EncryptInit_ex(aes, EVP_aes_128_ctr(), NULL, key, iv) != 1 ||
        EVP_EncryptUpdate(aes, signature, &out_len, response + 40 + cert_size, 64) != 1 ||
        out_len != 64)
        goto done;
    sha(EVP_sha256(), digest, response, 32, c->auth_public, 32);
    p = response + 36;
    container = d2i_PKCS7(NULL, &p, (long)cert_size);
    if (container == NULL || !PKCS7_type_is_signed(container) ||
        sk_X509_num(container->d.sign->cert) < 1 ||
        (signer = X509_get_pubkey(sk_X509_value(container->d.sign->cert, 0))) == NULL)
        goto done;
    sig = ECDSA_SIG_new();
    r = BN_bin2bn(signature, 32, NULL);
    s = BN_bin2bn(signature + 32, 32, NULL);
    if (sig == NULL || r == NULL || s == NULL || ECDSA_SIG_set0(sig, r, s) != 1)
        goto done;
    r = s = NULL;
    der_size = i2d_ECDSA_SIG(sig, &cursor);
    EVP_PKEY_CTX_free(ctx);
    ctx = EVP_PKEY_CTX_new(signer, NULL);
    ok = der_size > 0 && ctx != NULL && EVP_PKEY_verify_init(ctx) == 1 &&
         EVP_PKEY_verify(ctx, der, (size_t)der_size, digest, 32) == 1;
done:
    BN_free(r);
    BN_free(s);
    ECDSA_SIG_free(sig);
    PKCS7_free(container);
    EVP_CIPHER_CTX_free(aes);
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(mine);
    EVP_PKEY_free(theirs);
    EVP_PKEY_free(signer);
    if (!ok)
        return -1;
    *certificate = response + 36;
    *certificate_size = cert_size;
    return 0;
}

static void counter_nonce(uint8_t nonce[12], uint64_t n)
{
    int i;

    memset(nonce, 0, 12);
    for (i = 0; i < 8; i++)
        nonce[4 + i] = (uint8_t)(n >> (8 * i));
}

static size_t seal(const uint8_t key[32], uint64_t *counter, const uint8_t *in, size_t size,
                   uint8_t *out, size_t capacity)
{
    uint8_t nonce[12];

    if (size > 0xffff || 2 + size + 16 > capacity)
        return 0;
    out[0] = (uint8_t)size;
    out[1] = (uint8_t)(size >> 8);
    counter_nonce(nonce, (*counter)++);
    if (aead(1, key, nonce, out, 2, in, size, out + 2, out + 2 + size) != 0)
        return 0;
    return 2 + size + 16;
}

static long open_frames(const uint8_t key[32], uint64_t *counter, const uint8_t *in, size_t size,
                        uint8_t *out, size_t capacity, size_t *out_size)
{
    size_t pos = 0;
    uint8_t nonce[12], tag[16];

    *out_size = 0;
    while (size - pos >= 2) {
        size_t n = (size_t)in[pos] | ((size_t)in[pos + 1] << 8);

        if (size - pos < 2 + n + 16)
            break;
        if (*out_size + n > capacity)
            return -1;
        memcpy(tag, in + pos + 2 + n, 16);
        counter_nonce(nonce, *counter);
        if (aead(0, key, nonce, in + pos, 2, in + pos + 2, n, out + *out_size, tag))
            return -1;
        (*counter)++;
        *out_size += n;
        pos += 2 + n + 16;
    }
    return (long)pos;
}

size_t controller_encrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                          uint8_t *out, size_t capacity)
{
    return seal(c->write_key, &c->write_counter, in, size, out, capacity);
}

long controller_decrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                        uint8_t *out, size_t capacity, size_t *out_size)
{
    return open_frames(c->read_key, &c->read_counter, in, size, out, capacity, out_size);
}

void controller_screen_key(const struct airplay_controller *c, uint64_t connection_id,
                           uint8_t key[32])
{
    char salt[64];

    snprintf(salt, sizeof(salt), "DataStream-Salt%llu", (unsigned long long)connection_id);
    hkdf(key, c->shared, 32, salt, "DataStream-Output-Encryption-Key");
}

size_t controller_screen_message(const uint8_t key[32], uint64_t counter, unsigned opcode,
                                 uint64_t sender_ntp, const uint8_t *body, size_t size,
                                 uint8_t *out, size_t capacity)
{
    size_t total = 128 + size + (opcode == 0 ? 16 : 0);
    uint8_t nonce[12];
    int i;

    if (total > capacity)
        return 0;
    memset(out, 0, 128);
    for (i = 0; i < 4; i++)
        out[i] = (uint8_t)((total - 128) >> (8 * i));
    out[4] = (uint8_t)opcode;
    for (i = 0; i < 8; i++)
        out[8 + i] = (uint8_t)(sender_ntp >> (8 * i));
    if (opcode != 0) {
        memcpy(out + 128, body, size);
        return total;
    }
    counter_nonce(nonce, counter);
    if (aead(1, key, nonce, out, 128, body, size, out + 128, out + 128 + size) != 0)
        return 0;
    return total;
}

void controller_event_keys(struct airplay_controller *c)
{
    hkdf(c->event_write_key, c->shared, 32, "Events-Salt", "Events-Read-Encryption-Key");
    hkdf(c->event_read_key, c->shared, 32, "Events-Salt", "Events-Write-Encryption-Key");
    c->event_read_counter = c->event_write_counter = 0;
}

size_t controller_event_encrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                                uint8_t *out, size_t capacity)
{
    return seal(c->event_write_key, &c->event_write_counter, in, size, out, capacity);
}

long controller_event_decrypt(struct airplay_controller *c, const uint8_t *in, size_t size,
                              uint8_t *out, size_t capacity, size_t *out_size)
{
    return open_frames(c->event_read_key, &c->event_read_counter, in, size, out, capacity,
                       out_size);
}
