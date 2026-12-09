/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Client TLS for a lockdown session or a lockdown service, over bytes the
 * caller moves (OpenSSL memory BIOs), so it runs on the probe's USBMUX TCP
 * connections.
 *
 * Ported from DiPlay (https://github.com/shihabal3amri/DiPlay), commit
 * 32f00ff21790a4a57315f02714932d5d59fdfe54, GPL-3.0:
 *   shared/src/main/java/com/shilapi/xcertplay/transport/LockdownTlsEngineFactory.kt
 *     (the pair record's root certificate and key are the client identity
 *      for both the session and service channels; the peer certificate is
 *      not verified, because the channel is a USB link to the paired iPhone)
 *   shared/src/main/java/com/shilapi/xcertplay/transport/TlsDuplexChannel.kt
 *     (handshake before any data, close_notify on close)
 * Copyright (c) the DiPlay contributors. Rewritten in C on OpenSSL by the
 * SyncPlay contributors, 2026.
 *
 * On the QNX SDK's OpenSSL 0.9.8m the only protocol is TLS 1.0. Host
 * builds with OpenSSL 3 negotiate the newest version both sides accept,
 * and SYNCPLAY_OPENSSL_LEGACY_TLS forces the TLS 1.0 path for tests. */
#ifndef SYNCPLAY_LOCKDOWN_TLS_H
#define SYNCPLAY_LOCKDOWN_TLS_H

#include <stddef.h>
#include <stdint.h>

struct syncplay_tls;

/* certificate_pem and private_key_pem are the pair record's
 * RootCertificate and RootPrivateKey. Returns NULL on failure. */
struct syncplay_tls *syncplay_tls_client_new(const char *certificate_pem,
                                             const char *private_key_pem);
void syncplay_tls_free(struct syncplay_tls *tls);

/* Bytes received from the peer. Returns 0, or -1 when they cannot be
 * buffered. */
int syncplay_tls_feed(struct syncplay_tls *tls, const uint8_t *bytes, size_t size);

/* Move up to capacity bytes that must be sent to the peer. */
size_t syncplay_tls_take_output(struct syncplay_tls *tls, uint8_t *output, size_t capacity);

/* Advance the handshake: 1 when complete, 0 when it needs peer bytes
 * (send the output first), -1 on failure. */
int syncplay_tls_handshake(struct syncplay_tls *tls);

/* Encrypt application bytes into the output. Returns 0 or -1. */
int syncplay_tls_write(struct syncplay_tls *tls, const uint8_t *bytes, size_t size);

/* Decrypt into output: the byte count, 0 when more peer bytes are needed,
 * -1 when the peer closed or on error. */
long syncplay_tls_read(struct syncplay_tls *tls, uint8_t *output, size_t capacity);

/* Queue close_notify in the output. */
void syncplay_tls_close_notify(struct syncplay_tls *tls);

/* Negotiated protocol and cipher names, "none" before the handshake. */
const char *syncplay_tls_version(const struct syncplay_tls *tls);
const char *syncplay_tls_cipher(const struct syncplay_tls *tls);

/* After a failure: the alert received from the peer and the alert sent
 * (TLS alert numbers, -1 for none) and the first OpenSSL error code. */
void syncplay_tls_failure(const struct syncplay_tls *tls, int *received_alert,
                          int *sent_alert, unsigned long *openssl_error);

#endif
