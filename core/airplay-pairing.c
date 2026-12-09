/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See airplay-pairing.h for the DiPlay files this follows (commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0, Copyright (c) the
 * DiPlay contributors). Written in C for SyncPlay, 2026. */
#include "airplay-pairing.h"

#include <string.h>

#include <openssl/bn.h>

#include "airplay-crypto.h"

/* ---- TLV8 ---- */

long syncplay_tlv8_get(const uint8_t *body, size_t size, uint8_t type, uint8_t *value,
                       size_t capacity)
{
    size_t pos = 0, have = 0;
    int found = 0, previous_type = -1;
    unsigned previous_length = 0;

    while (pos + 2 <= size) {
        uint8_t item = body[pos];
        unsigned length = body[pos + 1];

        if (pos + 2 + length > size)
            break;
        if (item == type) {
            /* A fragment continues the previous item of the same type
             * when that one was 255 bytes long; otherwise it replaces it. */
            if (!(found && previous_type == type && previous_length == 255))
                have = 0;
            if (have + length > capacity)
                return -1;
            memcpy(value + have, body + pos + 2, length);
            have += length;
            found = 1;
        }
        previous_type = item;
        previous_length = length;
        pos += 2 + length;
    }
    return found ? (long)have : -1;
}

size_t syncplay_tlv8_put(uint8_t *out, size_t used, size_t capacity, uint8_t type,
                         const uint8_t *value, size_t size)
{
    size_t offset = 0;

    do {
        size_t length = size - offset > 255 ? 255 : size - offset;

        if (used + 2 + length > capacity)
            return 0;
        out[used] = type;
        out[used + 1] = (uint8_t)length;
        if (length > 0)
            memcpy(out + used + 2, value + offset, length);
        used += 2 + length;
        offset += length;
    } while (offset < size);
    return used;
}

/* ---- Identity ---- */

int syncplay_airplay_identity_generate(struct syncplay_airplay_identity *identity,
                                       syncplay_random_fn random)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t uuid[16];
    int i, j = 0;

    memset(identity, 0, sizeof(*identity));
    if (random(identity->seed, 32) != 0 || random(uuid, sizeof(uuid)) != 0 ||
        syncplay_ed25519_public(identity->public_key, identity->seed) != 0)
        return -1;
    uuid[6] = (uint8_t)((uuid[6] & 0x0f) | 0x40);
    uuid[8] = (uint8_t)((uuid[8] & 0x3f) | 0x80);
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            identity->pairing_id[j++] = '-';
        identity->pairing_id[j++] = hex[uuid[i] >> 4];
        identity->pairing_id[j++] = hex[uuid[i] & 0x0f];
    }
    identity->pairing_id[j] = '\0';
    return 0;
}

static const uint8_t identity_magic[5] = { 'S', 'P', 'A', 'I', 1 };

size_t syncplay_airplay_identity_save(const struct syncplay_airplay_identity *identity,
                                      uint8_t *out, size_t capacity)
{
    size_t used = 0, need = 5 + 32 + 36 + 1;
    unsigned i;

    for (i = 0; i < identity->controller_count; i++)
        need += 1 + strlen(identity->controllers[i].id) + 32;
    if (need > capacity || strlen(identity->pairing_id) != 36)
        return 0;
    memcpy(out, identity_magic, 5);
    used = 5;
    memcpy(out + used, identity->seed, 32);
    used += 32;
    memcpy(out + used, identity->pairing_id, 36);
    used += 36;
    out[used++] = (uint8_t)identity->controller_count;
    for (i = 0; i < identity->controller_count; i++) {
        size_t n = strlen(identity->controllers[i].id);

        out[used++] = (uint8_t)n;
        memcpy(out + used, identity->controllers[i].id, n);
        used += n;
        memcpy(out + used, identity->controllers[i].public_key, 32);
        used += 32;
    }
    return used;
}

int syncplay_airplay_identity_load(struct syncplay_airplay_identity *identity,
                                   const uint8_t *data, size_t size)
{
    size_t pos = 5 + 32 + 36 + 1;
    unsigned i, count;

    memset(identity, 0, sizeof(*identity));
    if (size < pos || memcmp(data, identity_magic, 5) != 0)
        return -1;
    memcpy(identity->seed, data + 5, 32);
    memcpy(identity->pairing_id, data + 37, 36);
    identity->pairing_id[36] = '\0';
    count = data[73];
    if (count > SYNCPLAY_AIRPLAY_MAX_CONTROLLERS)
        return -1;
    for (i = 0; i < count; i++) {
        size_t n;

        if (pos + 1 > size)
            return -1;
        n = data[pos++];
        if (n == 0 || n > SYNCPLAY_AIRPLAY_ID_MAX || pos + n + 32 > size)
            return -1;
        memcpy(identity->controllers[i].id, data + pos, n);
        identity->controllers[i].id[n] = '\0';
        pos += n;
        memcpy(identity->controllers[i].public_key, data + pos, 32);
        pos += 32;
    }
    identity->controller_count = count;
    if (pos != size || syncplay_ed25519_public(identity->public_key, identity->seed) != 0)
        return -1;
    return 0;
}

/* ---- SRP-6a (RFC 5054 3072-bit group, SHA-512, the AirPlay variant) ---- */

static const char srp_n_hex[] =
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

enum { SRP_BYTES = 384 };
static const char srp_user[] = "Pair-Setup";
static const char srp_code[] = "3939";

struct srp {
    BN_CTX *ctx;
    BIGNUM *n, *g, *k, *v;
};

static int bn_pad(const BIGNUM *value, uint8_t out[SRP_BYTES])
{
    int bytes = BN_num_bytes(value);

    if (bytes > SRP_BYTES)
        return -1;
    memset(out, 0, SRP_BYTES);
    BN_bn2bin(value, out + SRP_BYTES - bytes);
    return 0;
}

static void srp_free(struct srp *s)
{
    if (s->ctx != NULL)
        BN_CTX_free(s->ctx);
    if (s->n != NULL)
        BN_free(s->n);
    if (s->g != NULL)
        BN_free(s->g);
    if (s->k != NULL)
        BN_free(s->k);
    if (s->v != NULL)
        BN_clear_free(s->v);
    memset(s, 0, sizeof(*s));
}

/* N, g, k = H(N | pad(g)) and the verifier v = g^x, x = H(salt | H(I:P)). */
static int srp_start(struct srp *s, const uint8_t salt[16])
{
    uint8_t n_bytes[SRP_BYTES], g_bytes[SRP_BYTES], digest[64], inner[64];
    BIGNUM *x = NULL;
    int ok;

    memset(s, 0, sizeof(*s));
    s->ctx = BN_CTX_new();
    s->g = BN_new();
    s->k = BN_new();
    s->v = BN_new();
    x = BN_new();
    ok = s->ctx != NULL && s->g != NULL && s->k != NULL && s->v != NULL && x != NULL &&
         BN_hex2bn(&s->n, srp_n_hex) == (int)sizeof(srp_n_hex) - 1 && BN_set_word(s->g, 5) &&
         bn_pad(s->n, n_bytes) == 0 && bn_pad(s->g, g_bytes) == 0 &&
         syncplay_sha512(digest, n_bytes, SRP_BYTES, g_bytes, SRP_BYTES, NULL, 0, NULL, 0) == 0 &&
         BN_bin2bn(digest, 64, s->k) != NULL &&
         syncplay_sha512(inner, (const uint8_t *)srp_user, strlen(srp_user),
                         (const uint8_t *)":", 1, (const uint8_t *)srp_code, strlen(srp_code),
                         NULL, 0) == 0 &&
         syncplay_sha512(digest, salt, 16, inner, 64, NULL, 0, NULL, 0) == 0 &&
         BN_bin2bn(digest, 64, x) != NULL && BN_mod_exp(s->v, s->g, x, s->n, s->ctx);
    if (x != NULL)
        BN_clear_free(x);
    memset(digest, 0, sizeof(digest));
    memset(inner, 0, sizeof(inner));
    if (!ok)
        srp_free(s);
    return ok ? 0 : -1;
}

/* B = k*v + g^b mod N */
static int srp_server_public(const uint8_t salt[16], const uint8_t secret[32],
                             uint8_t out[SRP_BYTES])
{
    struct srp s;
    BIGNUM *b = NULL, *kv = NULL, *gb = NULL, *big_b = NULL;
    int ok;

    if (srp_start(&s, salt) != 0)
        return -1;
    b = BN_bin2bn(secret, 32, NULL);
    kv = BN_new();
    gb = BN_new();
    big_b = BN_new();
    ok = b != NULL && kv != NULL && gb != NULL && big_b != NULL &&
         BN_mod_mul(kv, s.k, s.v, s.n, s.ctx) && BN_mod_exp(gb, s.g, b, s.n, s.ctx) &&
         BN_mod_add(big_b, kv, gb, s.n, s.ctx) && bn_pad(big_b, out) == 0;
    if (b != NULL)
        BN_clear_free(b);
    if (kv != NULL)
        BN_free(kv);
    if (gb != NULL)
        BN_clear_free(gb);
    if (big_b != NULL)
        BN_free(big_b);
    srp_free(&s);
    return ok ? 0 : -1;
}

/* Check the client's proof; on success write K and the server proof. */
static int srp_verify(const uint8_t salt[16], const uint8_t secret[32],
                      const uint8_t server_public[SRP_BYTES], const uint8_t *client_public,
                      size_t client_public_size, const uint8_t proof[64], uint8_t key[64],
                      uint8_t server_proof[64])
{
    struct srp s;
    uint8_t a_pad[SRP_BYTES], digest[64], hn[64], hg[64], hi[64], s_bytes[SRP_BYTES];
    uint8_t joined[64 + 64 + 16 + SRP_BYTES + SRP_BYTES + 64], g_byte = 5;
    BIGNUM *a = NULL, *b = NULL, *u = NULL, *t = NULL, *secret_s = NULL;
    size_t used;
    int ok, i, s_size;

    if (client_public_size == 0 || client_public_size > SRP_BYTES || srp_start(&s, salt) != 0)
        return -1;
    a = BN_bin2bn(client_public, (int)client_public_size, NULL);
    b = BN_bin2bn(secret, 32, NULL);
    u = BN_new();
    t = BN_new();
    secret_s = BN_new();
    ok = a != NULL && b != NULL && u != NULL && t != NULL && secret_s != NULL &&
         BN_nnmod(t, a, s.n, s.ctx) && !BN_is_zero(t) && bn_pad(a, a_pad) == 0 &&
         syncplay_sha512(digest, a_pad, SRP_BYTES, server_public, SRP_BYTES, NULL, 0, NULL, 0) ==
             0 &&
         BN_bin2bn(digest, 64, u) != NULL &&
         /* S = (A * v^u)^b mod N */
         BN_mod_exp(t, s.v, u, s.n, s.ctx) && BN_mod_mul(t, a, t, s.n, s.ctx) &&
         BN_mod_exp(secret_s, t, b, s.n, s.ctx);
    if (ok) {
        s_size = BN_num_bytes(secret_s);
        BN_bn2bin(secret_s, s_bytes);
        ok = syncplay_sha512(key, s_bytes, (size_t)s_size, NULL, 0, NULL, 0, NULL, 0) == 0;
    }
    if (ok) {
        uint8_t n_bytes[SRP_BYTES];

        ok = bn_pad(s.n, n_bytes) == 0 &&
             syncplay_sha512(hn, n_bytes, SRP_BYTES, NULL, 0, NULL, 0, NULL, 0) == 0 &&
             syncplay_sha512(hg, &g_byte, 1, NULL, 0, NULL, 0, NULL, 0) == 0 &&
             syncplay_sha512(hi, (const uint8_t *)srp_user, strlen(srp_user), NULL, 0, NULL, 0,
                             NULL, 0) == 0;
    }
    if (ok) {
        /* M1 = H(H(N) xor H(g) | H(I) | s | pad(A) | pad(B) | K) */
        for (i = 0; i < 64; i++)
            joined[i] = (uint8_t)(hn[i] ^ hg[i]);
        used = 64;
        memcpy(joined + used, hi, 64);
        used += 64;
        memcpy(joined + used, salt, 16);
        used += 16;
        memcpy(joined + used, a_pad, SRP_BYTES);
        used += SRP_BYTES;
        memcpy(joined + used, server_public, SRP_BYTES);
        used += SRP_BYTES;
        memcpy(joined + used, key, 64);
        used += 64;
        ok = syncplay_sha512(digest, joined, used, NULL, 0, NULL, 0, NULL, 0) == 0 &&
             !syncplay_crypto_differ(digest, proof, 64) &&
             syncplay_sha512(server_proof, a_pad, SRP_BYTES, proof, 64, key, 64, NULL, 0) == 0;
    }
    if (a != NULL)
        BN_free(a);
    if (b != NULL)
        BN_clear_free(b);
    if (u != NULL)
        BN_free(u);
    if (t != NULL)
        BN_clear_free(t);
    if (secret_s != NULL)
        BN_clear_free(secret_s);
    srp_free(&s);
    memset(s_bytes, 0, sizeof(s_bytes));
    if (!ok)
        memset(key, 0, 64);
    return ok ? 0 : -1;
}

/* ---- Pairing ---- */

void syncplay_pairing_init(struct syncplay_pairing *pairing,
                           struct syncplay_airplay_identity *identity, syncplay_random_fn random)
{
    memset(pairing, 0, sizeof(*pairing));
    pairing->identity = identity;
    pairing->random = random;
    pairing->m1_method = -1;
    pairing->m1_flags = -1;
}

static void nonce_label(uint8_t nonce[12], const char *label)
{
    memset(nonce, 0, 12);
    memcpy(nonce + 4, label, 8);
}

static size_t error_body(uint8_t *out, size_t capacity, uint8_t state)
{
    static const uint8_t authentication = 2;
    size_t used = syncplay_tlv8_put(out, 0, capacity, SYNCPLAY_TLV_STATE, &state, 1);

    return used == 0 ? 0 : syncplay_tlv8_put(out, used, capacity, SYNCPLAY_TLV_ERROR,
                                             &authentication, 1);
}

static long read_state(const uint8_t *body, size_t size)
{
    uint8_t state;

    return syncplay_tlv8_get(body, size, SYNCPLAY_TLV_STATE, &state, 1) == 1 ? state : -1;
}

/* Seal sub (TLV) with key and the 8-character label; append as type 5. */
static size_t put_sealed(uint8_t *out, size_t used, size_t capacity, const uint8_t key[32],
                         const char *label, const uint8_t *sub, size_t sub_size)
{
    uint8_t nonce[12], sealed[512];

    if (sub_size + 16 > sizeof(sealed))
        return 0;
    nonce_label(nonce, label);
    syncplay_aead_seal(key, nonce, NULL, 0, sub, sub_size, sealed, sealed + sub_size);
    return syncplay_tlv8_put(out, used, capacity, SYNCPLAY_TLV_ENCRYPTED_DATA, sealed,
                             sub_size + 16);
}

/* Open type 5 of body with key and label into sub. Returns its size or -1. */
static long open_sealed(const uint8_t *body, size_t size, const uint8_t key[32],
                        const char *label, uint8_t *sub, size_t capacity)
{
    uint8_t sealed[1024], nonce[12];
    long n = syncplay_tlv8_get(body, size, SYNCPLAY_TLV_ENCRYPTED_DATA, sealed, sizeof(sealed));

    if (n < 16 || (size_t)n - 16 > capacity)
        return -1;
    nonce_label(nonce, label);
    if (syncplay_aead_open(key, nonce, NULL, 0, sealed, (size_t)n - 16, sealed + n - 16, sub) != 0)
        return -1;
    return n - 16;
}

static void remember_controller(struct syncplay_pairing *pairing, const char *id,
                                const uint8_t public_key[32])
{
    struct syncplay_airplay_identity *identity = pairing->identity;
    unsigned i;

    for (i = 0; i < identity->controller_count; i++)
        if (strcmp(identity->controllers[i].id, id) == 0)
            break;
    if (i == identity->controller_count) {
        if (identity->controller_count == SYNCPLAY_AIRPLAY_MAX_CONTROLLERS) {
            memmove(&identity->controllers[0], &identity->controllers[1],
                    sizeof(identity->controllers[0]) * (SYNCPLAY_AIRPLAY_MAX_CONTROLLERS - 1));
            i = SYNCPLAY_AIRPLAY_MAX_CONTROLLERS - 1;
        } else {
            identity->controller_count++;
        }
    }
    memset(&identity->controllers[i], 0, sizeof(identity->controllers[i]));
    strcpy(identity->controllers[i].id, id);
    memcpy(identity->controllers[i].public_key, public_key, 32);
    pairing->controller_index = i;
    pairing->identity_changed = 1;
}

enum syncplay_pairing_event syncplay_pair_setup(struct syncplay_pairing *pairing,
                                                const uint8_t *body, size_t size, uint8_t *out,
                                                size_t capacity, size_t *out_size)
{
    struct syncplay_airplay_identity *identity = pairing->identity;
    long state = read_state(body, size);
    uint8_t value[SRP_BYTES], proof[64], server_proof[64], one = 0;
    size_t used = 0;
    long n;

    *out_size = 0;
    if (state == 1) {
        uint8_t flags[4];
        long flag_size;
        int i;

        pairing->m1_method = syncplay_tlv8_get(body, size, SYNCPLAY_TLV_METHOD, &one, 1) == 1
                                 ? one : -1;
        flag_size = syncplay_tlv8_get(body, size, SYNCPLAY_TLV_FLAGS, flags, sizeof(flags));
        pairing->m1_flags = -1;
        if (flag_size >= 0) {
            pairing->m1_flags = 0;
            for (i = 0; i < flag_size; i++)
                pairing->m1_flags |= (long)flags[i] << (8 * i);
        }
        pairing->setup_state = 0;
        if (pairing->random(pairing->salt, 16) != 0 ||
            pairing->random(pairing->server_secret, 32) != 0 ||
            srp_server_public(pairing->salt, pairing->server_secret, pairing->server_public) != 0)
            return (*out_size = error_body(out, capacity, 2)), SYNCPLAY_PAIRING_UNEXPECTED;
        one = 2;
        used = syncplay_tlv8_put(out, 0, capacity, SYNCPLAY_TLV_STATE, &one, 1);
        if (used != 0)
            used = syncplay_tlv8_put(out, used, capacity, SYNCPLAY_TLV_PUBLIC_KEY,
                                     pairing->server_public, SRP_BYTES);
        if (used != 0)
            used = syncplay_tlv8_put(out, used, capacity, SYNCPLAY_TLV_SALT, pairing->salt, 16);
        *out_size = used;
        pairing->setup_state = 2;
        return SYNCPLAY_PAIRING_SETUP_M2_SENT;
    }
    if (state == 3 && pairing->setup_state == 2) {
        n = syncplay_tlv8_get(body, size, SYNCPLAY_TLV_PUBLIC_KEY, value, sizeof(value));
        if (n <= 0 || syncplay_tlv8_get(body, size, SYNCPLAY_TLV_PROOF, proof, 64) != 64 ||
            srp_verify(pairing->salt, pairing->server_secret, pairing->server_public, value,
                       (size_t)n, proof, pairing->session_key, server_proof) != 0) {
            pairing->setup_state = 0;
            *out_size = error_body(out, capacity, 4);
            return SYNCPLAY_PAIRING_SETUP_PROOF_REJECTED;
        }
        one = 4;
        used = syncplay_tlv8_put(out, 0, capacity, SYNCPLAY_TLV_STATE, &one, 1);
        if (used != 0)
            used = syncplay_tlv8_put(out, used, capacity, SYNCPLAY_TLV_PROOF, server_proof, 64);
        *out_size = used;
        pairing->setup_state = 4;
        return SYNCPLAY_PAIRING_SETUP_M4_SENT;
    }
    if (state == 5 && pairing->setup_state == 4) {
        uint8_t key[32], sign_key[32], sub[600], id[SYNCPLAY_AIRPLAY_ID_MAX], ltpk[32];
        uint8_t signature[64], signed_data[32 + SYNCPLAY_AIRPLAY_ID_MAX + 32], reply[200];
        char controller[SYNCPLAY_AIRPLAY_ID_MAX + 1];
        long sub_size, id_size;
        size_t reply_size;

        if (syncplay_hkdf_sha512(key, 32, pairing->session_key, 64, "Pair-Setup-Encrypt-Salt",
                                 "Pair-Setup-Encrypt-Info") != 0 ||
            (sub_size = open_sealed(body, size, key, "PS-Msg05", sub, sizeof(sub))) < 0 ||
            (id_size = syncplay_tlv8_get(sub, (size_t)sub_size, SYNCPLAY_TLV_IDENTIFIER, id,
                                         sizeof(id))) <= 0 ||
            syncplay_tlv8_get(sub, (size_t)sub_size, SYNCPLAY_TLV_PUBLIC_KEY, ltpk, 32) != 32 ||
            syncplay_tlv8_get(sub, (size_t)sub_size, SYNCPLAY_TLV_SIGNATURE, signature, 64) !=
                64 ||
            syncplay_hkdf_sha512(sign_key, 32, pairing->session_key, 64,
                                 "Pair-Setup-Controller-Sign-Salt",
                                 "Pair-Setup-Controller-Sign-Info") != 0) {
            pairing->setup_state = 0;
            *out_size = error_body(out, capacity, 6);
            return SYNCPLAY_PAIRING_SETUP_M5_REJECTED;
        }
        memcpy(signed_data, sign_key, 32);
        memcpy(signed_data + 32, id, (size_t)id_size);
        memcpy(signed_data + 32 + id_size, ltpk, 32);
        if (syncplay_ed25519_verify(signature, ltpk, signed_data, 32 + (size_t)id_size + 32) !=
            0) {
            pairing->setup_state = 0;
            *out_size = error_body(out, capacity, 6);
            return SYNCPLAY_PAIRING_SETUP_M5_REJECTED;
        }
        memcpy(controller, id, (size_t)id_size);
        controller[id_size] = '\0';
        if (strlen(controller) != (size_t)id_size) {
            pairing->setup_state = 0;
            *out_size = error_body(out, capacity, 6);
            return SYNCPLAY_PAIRING_SETUP_M5_REJECTED;
        }
        remember_controller(pairing, controller, ltpk);
        /* The accessory's answer: its id, key and signature, sealed. */
        if (syncplay_hkdf_sha512(sign_key, 32, pairing->session_key, 64,
                                 "Pair-Setup-Accessory-Sign-Salt",
                                 "Pair-Setup-Accessory-Sign-Info") != 0)
            return (*out_size = error_body(out, capacity, 6)), SYNCPLAY_PAIRING_UNEXPECTED;
        memcpy(signed_data, sign_key, 32);
        memcpy(signed_data + 32, identity->pairing_id, 36);
        memcpy(signed_data + 68, identity->public_key, 32);
        if (syncplay_ed25519_sign(signature, identity->seed, identity->public_key, signed_data,
                                  100) != 0)
            return (*out_size = error_body(out, capacity, 6)), SYNCPLAY_PAIRING_UNEXPECTED;
        reply_size = syncplay_tlv8_put(reply, 0, sizeof(reply), SYNCPLAY_TLV_IDENTIFIER,
                                       (const uint8_t *)identity->pairing_id, 36);
        if (reply_size != 0)
            reply_size = syncplay_tlv8_put(reply, reply_size, sizeof(reply),
                                           SYNCPLAY_TLV_PUBLIC_KEY, identity->public_key, 32);
        if (reply_size != 0)
            reply_size = syncplay_tlv8_put(reply, reply_size, sizeof(reply),
                                           SYNCPLAY_TLV_SIGNATURE, signature, 64);
        one = 6;
        used = syncplay_tlv8_put(out, 0, capacity, SYNCPLAY_TLV_STATE, &one, 1);
        if (used != 0 && reply_size != 0)
            used = put_sealed(out, used, capacity, key, "PS-Msg06", reply, reply_size);
        *out_size = used;
        pairing->setup_state = 6;
        memset(key, 0, sizeof(key));
        memset(sign_key, 0, sizeof(sign_key));
        return SYNCPLAY_PAIRING_SETUP_M6_SENT;
    }
    *out_size = error_body(out, capacity, (uint8_t)(state >= 0 ? state + 1 : 2));
    return SYNCPLAY_PAIRING_UNEXPECTED;
}

enum syncplay_pairing_event syncplay_pair_verify(struct syncplay_pairing *pairing,
                                                 const uint8_t *body, size_t size, uint8_t *out,
                                                 size_t capacity, size_t *out_size)
{
    struct syncplay_airplay_identity *identity = pairing->identity;
    long state = read_state(body, size);
    uint8_t one, signed_data[32 + SYNCPLAY_AIRPLAY_ID_MAX + 32], signature[64], sub[300];
    size_t used = 0, sub_size;

    *out_size = 0;
    if (state == 1) {
        pairing->verify_state = 0;
        pairing->verified = 0;
        if (syncplay_tlv8_get(body, size, SYNCPLAY_TLV_PUBLIC_KEY, pairing->peer_ephemeral, 32) !=
                32 ||
            pairing->random(pairing->ephemeral_secret, 32) != 0 ||
            syncplay_x25519(pairing->ephemeral_public, pairing->ephemeral_secret, NULL) != 0 ||
            syncplay_x25519(pairing->shared, pairing->ephemeral_secret,
                            pairing->peer_ephemeral) != 0 ||
            syncplay_hkdf_sha512(pairing->verify_key, 32, pairing->shared, 32,
                                 "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info") != 0) {
            *out_size = error_body(out, capacity, 2);
            return SYNCPLAY_PAIRING_VERIFY_REJECTED;
        }
        memcpy(signed_data, pairing->ephemeral_public, 32);
        memcpy(signed_data + 32, identity->pairing_id, 36);
        memcpy(signed_data + 68, pairing->peer_ephemeral, 32);
        if (syncplay_ed25519_sign(signature, identity->seed, identity->public_key, signed_data,
                                  100) != 0)
            return (*out_size = error_body(out, capacity, 2)), SYNCPLAY_PAIRING_UNEXPECTED;
        sub_size = syncplay_tlv8_put(sub, 0, sizeof(sub), SYNCPLAY_TLV_IDENTIFIER,
                                     (const uint8_t *)identity->pairing_id, 36);
        if (sub_size != 0)
            sub_size = syncplay_tlv8_put(sub, sub_size, sizeof(sub), SYNCPLAY_TLV_SIGNATURE,
                                         signature, 64);
        one = 2;
        used = syncplay_tlv8_put(out, 0, capacity, SYNCPLAY_TLV_STATE, &one, 1);
        if (used != 0)
            used = syncplay_tlv8_put(out, used, capacity, SYNCPLAY_TLV_PUBLIC_KEY,
                                     pairing->ephemeral_public, 32);
        if (used != 0 && sub_size != 0)
            used = put_sealed(out, used, capacity, pairing->verify_key, "PV-Msg02", sub,
                              sub_size);
        *out_size = used;
        pairing->verify_state = 2;
        return SYNCPLAY_PAIRING_VERIFY_M2_SENT;
    }
    if (state == 3 && pairing->verify_state == 2) {
        uint8_t id[SYNCPLAY_AIRPLAY_ID_MAX];
        long opened, id_size;
        unsigned i;

        opened = open_sealed(body, size, pairing->verify_key, "PV-Msg03", sub, sizeof(sub));
        if (opened < 0 ||
            (id_size = syncplay_tlv8_get(sub, (size_t)opened, SYNCPLAY_TLV_IDENTIFIER, id,
                                         sizeof(id))) <= 0 ||
            syncplay_tlv8_get(sub, (size_t)opened, SYNCPLAY_TLV_SIGNATURE, signature, 64) != 64) {
            pairing->verify_state = 0;
            *out_size = error_body(out, capacity, 4);
            return SYNCPLAY_PAIRING_VERIFY_REJECTED;
        }
        for (i = 0; i < identity->controller_count; i++)
            if (strlen(identity->controllers[i].id) == (size_t)id_size &&
                memcmp(identity->controllers[i].id, id, (size_t)id_size) == 0)
                break;
        if (i == identity->controller_count) {
            pairing->verify_state = 0;
            *out_size = error_body(out, capacity, 4);
            return SYNCPLAY_PAIRING_VERIFY_UNKNOWN_CONTROLLER;
        }
        memcpy(signed_data, pairing->peer_ephemeral, 32);
        memcpy(signed_data + 32, id, (size_t)id_size);
        memcpy(signed_data + 32 + id_size, pairing->ephemeral_public, 32);
        if (syncplay_ed25519_verify(signature, identity->controllers[i].public_key, signed_data,
                                    32 + (size_t)id_size + 32) != 0 ||
            syncplay_hkdf_sha512(pairing->read_key, 32, pairing->shared, 32, "Control-Salt",
                                 "Control-Write-Encryption-Key") != 0 ||
            syncplay_hkdf_sha512(pairing->write_key, 32, pairing->shared, 32, "Control-Salt",
                                 "Control-Read-Encryption-Key") != 0) {
            pairing->verify_state = 0;
            *out_size = error_body(out, capacity, 4);
            return SYNCPLAY_PAIRING_VERIFY_REJECTED;
        }
        one = 4;
        *out_size = syncplay_tlv8_put(out, 0, capacity, SYNCPLAY_TLV_STATE, &one, 1);
        pairing->verify_state = 4;
        pairing->verified = 1;
        pairing->controller_index = i;
        return SYNCPLAY_PAIRING_VERIFY_M4_SENT;
    }
    *out_size = error_body(out, capacity, (uint8_t)(state >= 0 ? state + 1 : 2));
    return SYNCPLAY_PAIRING_UNEXPECTED;
}

const char *syncplay_pairing_event_name(enum syncplay_pairing_event event)
{
    switch (event) {
    case SYNCPLAY_PAIRING_SETUP_M2_SENT: return "setup_m2_sent";
    case SYNCPLAY_PAIRING_SETUP_M4_SENT: return "setup_m4_sent";
    case SYNCPLAY_PAIRING_SETUP_PROOF_REJECTED: return "setup_proof_rejected";
    case SYNCPLAY_PAIRING_SETUP_M6_SENT: return "setup_m6_sent";
    case SYNCPLAY_PAIRING_SETUP_M5_REJECTED: return "setup_m5_rejected";
    case SYNCPLAY_PAIRING_VERIFY_M2_SENT: return "verify_m2_sent";
    case SYNCPLAY_PAIRING_VERIFY_M4_SENT: return "verify_m4_sent";
    case SYNCPLAY_PAIRING_VERIFY_UNKNOWN_CONTROLLER: return "verify_unknown_controller";
    case SYNCPLAY_PAIRING_VERIFY_REJECTED: return "verify_rejected";
    case SYNCPLAY_PAIRING_UNEXPECTED: return "unexpected";
    case SYNCPLAY_PAIRING_NONE: break;
    }
    return "none";
}

/* ---- Control channel ---- */

void syncplay_control_cipher_init(struct syncplay_control_cipher *cipher,
                                  const uint8_t read_key[32], const uint8_t write_key[32])
{
    memcpy(cipher->read_key, read_key, 32);
    memcpy(cipher->write_key, write_key, 32);
    cipher->read_counter = 0;
    cipher->write_counter = 0;
}

static void counter_nonce(uint8_t nonce[12], uint64_t counter)
{
    int i;

    memset(nonce, 0, 4);
    for (i = 0; i < 8; i++)
        nonce[4 + i] = (uint8_t)(counter >> (8 * i));
}

long syncplay_control_decrypt(struct syncplay_control_cipher *cipher, const uint8_t *in,
                              size_t size, uint8_t *out, size_t capacity, size_t *out_size)
{
    size_t pos = 0;
    uint8_t nonce[12];

    *out_size = 0;
    while (size - pos >= 2) {
        size_t length = (size_t)in[pos] | ((size_t)in[pos + 1] << 8);

        if (size - pos < 2 + length + 16)
            break;
        if (*out_size + length > capacity)
            return -1;
        counter_nonce(nonce, cipher->read_counter);
        if (syncplay_aead_open(cipher->read_key, nonce, in + pos, 2, in + pos + 2, length,
                               in + pos + 2 + length, out + *out_size) != 0)
            return -1;
        cipher->read_counter++;
        *out_size += length;
        pos += 2 + length + 16;
    }
    return (long)pos;
}

size_t syncplay_control_encrypt(struct syncplay_control_cipher *cipher, const uint8_t *in,
                                size_t size, uint8_t *out, size_t capacity)
{
    size_t pos = 0, used = 0;
    uint8_t nonce[12];

    do {
        size_t chunk = size - pos > 1024 ? 1024 : size - pos;

        if (used + 2 + chunk + 16 > capacity)
            return 0;
        out[used] = (uint8_t)chunk;
        out[used + 1] = (uint8_t)(chunk >> 8);
        counter_nonce(nonce, cipher->write_counter++);
        syncplay_aead_seal(cipher->write_key, nonce, out + used, 2, in + pos, chunk,
                           out + used + 2, out + used + 2 + chunk);
        used += 2 + chunk + 16;
        pos += chunk;
    } while (pos < size);
    return used;
}

int syncplay_pairing_event_keys(const struct syncplay_pairing *pairing, uint8_t read_key[32],
                                uint8_t write_key[32])
{
    if (pairing == NULL || !pairing->verified)
        return -1;
    if (syncplay_hkdf_sha512(read_key, 32, pairing->shared, 32, "Events-Salt",
                             "Events-Read-Encryption-Key") != 0 ||
        syncplay_hkdf_sha512(write_key, 32, pairing->shared, 32, "Events-Salt",
                             "Events-Write-Encryption-Key") != 0) {
        memset(read_key, 0, 32);
        memset(write_key, 0, 32);
        return -1;
    }
    return 0;
}
