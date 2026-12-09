/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Ported from DiPlay (https://github.com/shihabal3amri/DiPlay), commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/transport/LockdownTlsEngineFactory.kt
 *   shared/src/main/java/com/shilapi/xcertplay/transport/TlsDuplexChannel.kt
 * Copyright (c) the DiPlay contributors. Rewritten in C on OpenSSL by the
 * SyncPlay contributors, 2026. See lockdown-tls.h. */
#include "lockdown-tls.h"

#include <stdlib.h>
#include <string.h>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/opensslv.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#if OPENSSL_VERSION_NUMBER < 0x10000000L || defined(SYNCPLAY_OPENSSL_LEGACY_TLS)
#define SYNCPLAY_LEGACY_TLS 1
#endif

struct syncplay_tls {
    SSL_CTX *context;
    SSL *ssl;
    BIO *in;   /* bytes from the peer */
    BIO *out;  /* bytes for the peer */
    int received_alert;
    int sent_alert;
    unsigned long error;
};

/* OpenSSL before 1.1.0 must register its ciphers and digests first. */
static void tls_init(void)
{
#if OPENSSL_VERSION_NUMBER < 0x10100000L
    static int done;

    if (!done) {
        SSL_library_init();
        done = 1;
    }
#endif
}

static void on_info(const SSL *ssl, int where, int value)
{
    struct syncplay_tls *tls = SSL_get_app_data(ssl);

    if (tls == NULL || (where & SSL_CB_ALERT) == 0)
        return;
    if (where & SSL_CB_READ)
        tls->received_alert = value & 0xff;
    else
        tls->sent_alert = value & 0xff;
}

static int use_identity(SSL_CTX *context, const char *certificate_pem, const char *private_key_pem)
{
    BIO *bio = BIO_new_mem_buf((void *)certificate_pem, -1);
    X509 *certificate = bio != NULL ? PEM_read_bio_X509(bio, NULL, NULL, NULL) : NULL;
    EVP_PKEY *key = NULL;
    int ok;

    BIO_free(bio);
    bio = BIO_new_mem_buf((void *)private_key_pem, -1);
    if (bio != NULL)
        key = PEM_read_bio_PrivateKey(bio, NULL, NULL, NULL);
    BIO_free(bio);
    ok = certificate != NULL && key != NULL && SSL_CTX_use_certificate(context, certificate) == 1 &&
         SSL_CTX_use_PrivateKey(context, key) == 1 && SSL_CTX_check_private_key(context) == 1;
    X509_free(certificate);
    EVP_PKEY_free(key);
    return ok ? 0 : -1;
}

struct syncplay_tls *syncplay_tls_client_new(const char *certificate_pem,
                                             const char *private_key_pem)
{
    struct syncplay_tls *tls;
    char ciphers[] = "HIGH:MEDIUM:!aNULL:!eNULL:!EXP";

    if (certificate_pem == NULL || private_key_pem == NULL)
        return NULL;
    tls_init();
    tls = calloc(1, sizeof(*tls));
    if (tls == NULL)
        return NULL;
    tls->received_alert = -1;
    tls->sent_alert = -1;
#ifdef SYNCPLAY_LEGACY_TLS
    tls->context = SSL_CTX_new(TLSv1_client_method());
#else
    tls->context = SSL_CTX_new(TLS_client_method());
#endif
    if (tls->context == NULL)
        goto fail;
#if defined(SYNCPLAY_LEGACY_TLS) && OPENSSL_VERSION_NUMBER >= 0x10100000L
    /* Host test of the TLS 1.0 path: OpenSSL 3 refuses it above level 0,
     * and system configurations often raise the minimum version. */
    SSL_CTX_set_security_level(tls->context, 0);
    SSL_CTX_set_min_proto_version(tls->context, TLS1_VERSION);
    SSL_CTX_set_max_proto_version(tls->context, TLS1_VERSION);
#endif
    SSL_CTX_set_options(tls->context, SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3);
    SSL_CTX_set_verify(tls->context, SSL_VERIFY_NONE, NULL);
    SSL_CTX_set_info_callback(tls->context, on_info);
    if (SSL_CTX_set_cipher_list(tls->context, ciphers) != 1 ||
        use_identity(tls->context, certificate_pem, private_key_pem) != 0)
        goto fail;
    tls->ssl = SSL_new(tls->context);
    tls->in = BIO_new(BIO_s_mem());
    tls->out = BIO_new(BIO_s_mem());
    if (tls->ssl == NULL || tls->in == NULL || tls->out == NULL)
        goto fail;
    /* An empty input means "wait for more", not end of stream. */
    BIO_set_mem_eof_return(tls->in, -1);
    SSL_set_bio(tls->ssl, tls->in, tls->out);
    SSL_set_app_data(tls->ssl, tls);
    SSL_set_connect_state(tls->ssl);
    return tls;
fail:
    if (tls->ssl == NULL) {
        BIO_free(tls->in);
        BIO_free(tls->out);
    }
    tls->error = ERR_peek_error();
    ERR_clear_error();
    syncplay_tls_free(tls);
    return NULL;
}

void syncplay_tls_free(struct syncplay_tls *tls)
{
    if (tls == NULL)
        return;
    SSL_free(tls->ssl); /* also frees both BIOs */
    SSL_CTX_free(tls->context);
    free(tls);
}

int syncplay_tls_feed(struct syncplay_tls *tls, const uint8_t *bytes, size_t size)
{
    if (tls == NULL || (bytes == NULL && size != 0) || size > 0x7fffffff)
        return -1;
    if (size == 0)
        return 0;
    return BIO_write(tls->in, bytes, (int)size) == (int)size ? 0 : -1;
}

size_t syncplay_tls_take_output(struct syncplay_tls *tls, uint8_t *output, size_t capacity)
{
    int count;

    if (tls == NULL || output == NULL || capacity == 0)
        return 0;
    count = BIO_read(tls->out, output, capacity > 0x7fffffff ? 0x7fffffff : (int)capacity);
    return count > 0 ? (size_t)count : 0;
}

static int record_error(struct syncplay_tls *tls)
{
    if (tls->error == 0)
        tls->error = ERR_peek_error();
    ERR_clear_error();
    return -1;
}

int syncplay_tls_handshake(struct syncplay_tls *tls)
{
    int result, error;

    if (tls == NULL)
        return -1;
    result = SSL_do_handshake(tls->ssl);
    if (result == 1)
        return 1;
    error = SSL_get_error(tls->ssl, result);
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
        return 0;
    return record_error(tls);
}

int syncplay_tls_write(struct syncplay_tls *tls, const uint8_t *bytes, size_t size)
{
    if (tls == NULL || bytes == NULL || size == 0 || size > 0x7fffffff)
        return -1;
    return SSL_write(tls->ssl, bytes, (int)size) == (int)size ? 0 : record_error(tls);
}

long syncplay_tls_read(struct syncplay_tls *tls, uint8_t *output, size_t capacity)
{
    int result, error;

    if (tls == NULL || output == NULL || capacity == 0)
        return -1;
    result = SSL_read(tls->ssl, output, capacity > 0x7fffffff ? 0x7fffffff : (int)capacity);
    if (result > 0)
        return result;
    error = SSL_get_error(tls->ssl, result);
    if (error == SSL_ERROR_WANT_READ)
        return 0;
    if (error == SSL_ERROR_ZERO_RETURN)
        return -1;
    return record_error(tls);
}

void syncplay_tls_close_notify(struct syncplay_tls *tls)
{
    if (tls != NULL && tls->ssl != NULL)
        (void)SSL_shutdown(tls->ssl);
    ERR_clear_error();
}

const char *syncplay_tls_version(const struct syncplay_tls *tls)
{
    if (tls == NULL || tls->ssl == NULL || SSL_get_current_cipher(tls->ssl) == NULL)
        return "none";
    return SSL_get_version(tls->ssl);
}

const char *syncplay_tls_cipher(const struct syncplay_tls *tls)
{
    const SSL_CIPHER *cipher;

    if (tls == NULL || tls->ssl == NULL)
        return "none";
    cipher = SSL_get_current_cipher(tls->ssl);
    return cipher != NULL ? SSL_CIPHER_get_name(cipher) : "none";
}

void syncplay_tls_failure(const struct syncplay_tls *tls, int *received_alert,
                          int *sent_alert, unsigned long *openssl_error)
{
    if (received_alert != NULL)
        *received_alert = tls != NULL ? tls->received_alert : -1;
    if (sent_alert != NULL)
        *sent_alert = tls != NULL ? tls->sent_alert : -1;
    if (openssl_error != NULL)
        *openssl_error = tls != NULL ? tls->error : 0;
}
