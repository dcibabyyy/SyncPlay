/* Scripted host stand-in for the QNX USB client library, used to exercise
 * diagnostics/usb-host-probe.c. The iPhone before the CarPlay request matches
 * the configurations the APIM reported on 2026-11-28. SYNCPLAY_FAKE_USB
 * selects a scenario: accept (default), reject, none, busy, busyonce,
 * nocallback or noreenum. A zero event priority is rejected, as the APIM's
 * first run suggested it should be avoided. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <sys/usbdi.h>

#include "airplay-controller.h"
#include "bplist.h"
#include "h264-sample.h"
#include "iap2-control.h"
#include "iap2-link-frame.h"
#include "iap2-link.h"
#include "lockdown-pair.h"
#include "ncm.h"
#include "usbmux.h"

#include <errno.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef SYNCPLAY_FAKE_LIVE_OUT
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/ecdsa.h>
#include <openssl/err.h>
#include <openssl/pkcs7.h>
#include <openssl/rand.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

struct interface_entry {
    int phase, configuration, interface, alternate;
    unsigned char cls, subclass, protocol, endpoints;
};

static const struct interface_entry table[] = {
    { 0, 1, 0, 0, 0x06, 0x01, 0x01, 3 },
    { 0, 2, 0, 0, 0x01, 0x01, 0x00, 0 },
    { 0, 2, 1, 0, 0x01, 0x02, 0x00, 0 },
    { 0, 2, 1, 1, 0x01, 0x02, 0x00, 1 },
    { 0, 2, 2, 0, 0x03, 0x00, 0x00, 1 },
    { 0, 3, 0, 0, 0x06, 0x01, 0x01, 3 },
    { 0, 3, 1, 0, 0xff, 0xfe, 0x02, 2 },
    { 0, 4, 0, 0, 0x06, 0x01, 0x01, 3 },
    { 0, 4, 1, 0, 0xff, 0xfe, 0x02, 2 },
    { 0, 4, 2, 0, 0xff, 0xfd, 0x01, 0 },
    { 0, 4, 2, 1, 0xff, 0xfd, 0x01, 2 },
    { 0, 4, 2, 2, 0xff, 0xfd, 0x01, 2 },
    /* Configurations 5 and 6 as the APIM listed them on 2026-11-30. */
    { 1, 5, 0, 0, 0x06, 0x01, 0x01, 3 },
    { 1, 5, 1, 0, 0xff, 0xfe, 0x02, 2 },
    { 1, 5, 2, 0, 0x02, 0x0d, 0x00, 1 },
    { 1, 5, 3, 0, 0x0a, 0x00, 0x01, 0 },
    { 1, 5, 3, 1, 0x0a, 0x00, 0x01, 2 },
    { 1, 5, 4, 0, 0x02, 0x0d, 0x00, 0 },
    { 1, 5, 5, 0, 0x0a, 0x00, 0x01, 0 },
    { 1, 5, 5, 1, 0x0a, 0x00, 0x01, 2 },
    { 1, 6, 0, 0, 0x06, 0x01, 0x01, 3 },
    { 1, 6, 1, 0, 0xff, 0xfe, 0x02, 2 },
    { 1, 6, 2, 0, 0xff, 0xfd, 0x01, 0 },
    { 1, 6, 2, 1, 0xff, 0xfd, 0x01, 2 },
    { 1, 6, 2, 2, 0xff, 0xfd, 0x01, 2 },
    { 1, 6, 3, 0, 0x02, 0x0d, 0x00, 1 },
    { 1, 6, 4, 0, 0x0a, 0x00, 0x01, 0 },
    { 1, 6, 4, 1, 0x0a, 0x00, 0x01, 2 },
    { 1, 6, 5, 0, 0x02, 0x0d, 0x00, 0 },
    { 1, 6, 6, 0, 0x0a, 0x00, 0x01, 0 },
    { 1, 6, 6, 1, 0x0a, 0x00, 0x01, 2 }
};

struct usbd_connection { usbd_funcs_t *funcs; };
struct usbd_device { int attached; };
struct usbd_pipe { int open; struct usbd_device *device; };
struct usbd_urb { _Uint16t request, rtype, value, index; _Uint32t length, status, transferred;
    int bulk, nostatus; unsigned char *buffer; };

static struct usbd_connection connection_object;
static struct usbd_device device_objects[64];
static unsigned device_objects_used;
static struct usbd_pipe pipe_object;
static struct usbd_pipe bulk_in_pipe;
static struct usbd_pipe bulk_out_pipe;
static usbd_endpoint_descriptor_t endpoint_in = { 7, 5, 0x81, 0x02, 512, 0 };
static usbd_endpoint_descriptor_t endpoint_out = { 7, 5, 0x02, 0x02, 512, 0 };
/* The NCM data interface (configuration 6, interface 4, alternate 1). */
static struct usbd_pipe ncm_in_pipe;
static struct usbd_pipe ncm_out_pipe;
static struct usbd_pipe ncm_status_pipe;
static usbd_endpoint_descriptor_t ncm_endpoint_status = { 7, 5, 0x87, 0x03, 16, 9 };
static int ncm_link_open;
static unsigned ncm_status_sent;
static int phase;
static usbd_endpoint_descriptor_t ncm_endpoint_in = { 7, 5, 0x83, 0x02, 512, 0 };
static usbd_endpoint_descriptor_t ncm_endpoint_out = { 7, 5, 0x03, 0x02, 512, 0 };
static int ncm_alternate_selected;

/* A minimal iPhone USBMUX and lockdownd, driven by the bulk OUT pipe. It
 * answers QueryType, GetValue (ProductVersion, DevicePublicKey and
 * WiFiAddress), SetValue, Pair, StartSession and, inside the TLS session,
 * StartService. The DevicePublicKey is a throwaway RSA key made here. Pair
 * checks the certificates against it.
 * Pairing scenarios: pair (two pending answers, then accepted), pairlocked
 * (PasswordProtected, pending, accepted), pairdeny (UserDeniedPairing),
 * pairtimeout (always pending) and pairbadwifi. SYNCPLAY_FAKE_PAIRED_HOST
 * names a HostID the iPhone already trusts for StartSession; the root
 * certificate it expects is then read from SYNCPLAY_FAKE_TRUSTED_RECORD, or
 * else SYNCPLAY_PAIR_RECORD.
 * TLS (revision 15): after StartSession the lockdown connection switches to
 * a TLS server that requires a client certificate with the record's root
 * key, and so does the carkit service connection. Session scenarios:
 * tls12only (TLS 1.0 refused with protocol_version, as a modern iPhone
 * might), carkitrefuse (StartService error) and carkitplain (no service
 * TLS). */
static const char *scenario(void);
static uint8_t device_rx[32768];
static size_t device_rx_size;
static uint8_t device_tx[65536];
static size_t device_tx_size;
static uint16_t device_frame_sequence;
static EVP_PKEY *device_key;
static char device_key_pem[2048];
static unsigned pair_requests;
static char paired_host[64];
static EVP_PKEY *trusted_root;
static SSL_CTX *server_context;

enum { CARKIT_PORT = 49321 };

struct fake_conn {
    uint16_t device_port;
    uint16_t peer_port;
    uint32_t sequence;
    uint32_t acknowledgement;
    int open;
    uint8_t request[32768];
    size_t request_size;
    SSL *ssl;
    int handshake_done;
};

static struct fake_conn lockdown_fc = { SYNCPLAY_USBMUX_LOCKDOWN_PORT, 0, 0, 0, 0, { 0 }, 0, NULL, 0 };
static struct fake_conn carkit_fc = { CARKIT_PORT, 0, 0, 0, 0, { 0 }, 0, NULL, 0 };
/* A second, plaintext lockdown connection while the first is open: the
 * probe's USBMUX checks (revision 22). */
static struct fake_conn check_fc = { SYNCPLAY_USBMUX_LOCKDOWN_PORT, 0, 0, 0, 0, { 0 }, 0, NULL, 0 };
/* Scenarios ncmbreak and ncmbreakread (revision 22): selecting the NCM
 * alternate setting, or the first NCM read, stops USBMUX in both
 * directions until the accessory reopens the USBMUX pipes. */
static int mux_broken;
static int carkit_started;

static void device_queue(const uint8_t *bytes, size_t size)
{
    if (size <= sizeof(device_tx) - device_tx_size) {
        memcpy(device_tx + device_tx_size, bytes, size);
        device_tx_size += size;
    }
}

static void device_send_tcp(struct fake_conn *conn, uint8_t flags, const uint8_t *data, size_t size)
{
    uint8_t segment_bytes[8192], frame[8300];
    struct syncplay_tcp_segment segment;
    size_t segment_size, frame_size;

    segment.source_port = conn->device_port;
    segment.destination_port = conn->peer_port;
    segment.sequence = conn->sequence;
    segment.acknowledgement = conn->acknowledgement;
    segment.flags = flags;
    segment.data = data;
    segment.data_size = size;
    segment_size = syncplay_tcp_encode(&segment, segment_bytes, sizeof(segment_bytes));
    frame_size = syncplay_usbmux_encode_frame(SYNCPLAY_USBMUX_PROTOCOL_TCP, device_frame_sequence++,
                                              0, segment_bytes, segment_size, frame, sizeof(frame));
    device_queue(frame, frame_size);
    conn->sequence += (uint32_t)size;
}

/* Send TLS output in segments of at most 4,000 bytes. */
static void device_flush_tls(struct fake_conn *conn)
{
    uint8_t out[4000];
    int count;

    while ((count = BIO_read(SSL_get_wbio(conn->ssl), out, sizeof(out))) > 0)
        device_send_tcp(conn, SYNCPLAY_TCP_ACK, out, (size_t)count);
}

/* The DevicePublicKey: a PKCS#1 PEM of a key made for this run. */
static const char *device_public_key_pem(void)
{
    EVP_PKEY_CTX *context;
    unsigned char *der = NULL;
    char base64[1024];
    int der_size;

    if (device_key_pem[0] != '\0')
        return device_key_pem;
    context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
    if (context == NULL || EVP_PKEY_keygen_init(context) != 1 ||
        EVP_PKEY_CTX_set_rsa_keygen_bits(context, 2048) != 1 ||
        EVP_PKEY_keygen(context, &device_key) != 1) {
        EVP_PKEY_CTX_free(context);
        return NULL;
    }
    EVP_PKEY_CTX_free(context);
    der_size = i2d_PublicKey(device_key, &der);
    if (der_size <= 0 ||
        syncplay_base64_encode(der, (size_t)der_size, base64, sizeof(base64)) == 0) {
        OPENSSL_free(der);
        return NULL;
    }
    OPENSSL_free(der);
    snprintf(device_key_pem, sizeof(device_key_pem),
             "-----BEGIN RSA PUBLIC KEY-----\n%s\n-----END RSA PUBLIC KEY-----\n", base64);
    return device_key_pem;
}

static X509 *request_certificate(const char *body, size_t size, const char *name)
{
    static uint8_t pem[8192];
    size_t pem_size;
    BIO *bio;
    X509 *certificate = NULL;

    if (syncplay_plist_data(body, size, name, pem, sizeof(pem), &pem_size) != 0)
        return NULL;
    bio = BIO_new_mem_buf(pem, (int)pem_size);
    if (bio != NULL)
        certificate = PEM_read_bio_X509(bio, NULL, NULL, NULL);
    BIO_free(bio);
    return certificate;
}

/* Check the Pair request as an iPhone would need it: the device
 * certificate carries this iPhone's key and, like the host certificate, is
 * signed by the self-signed root. The root key becomes the trusted TLS
 * client identity. */
static int pair_request_valid(const char *body, size_t size, char *host_id, size_t capacity)
{
    X509 *root = request_certificate(body, size, "RootCertificate");
    X509 *host = request_certificate(body, size, "HostCertificate");
    X509 *device = request_certificate(body, size, "DeviceCertificate");
    int valid = 0;

    if (root != NULL && host != NULL && device != NULL && device_key != NULL) {
        EVP_PKEY *root_key = X509_get0_pubkey(root);

        valid = X509_verify(root, root_key) == 1 && X509_verify(host, root_key) == 1 &&
                X509_verify(device, root_key) == 1 &&
                EVP_PKEY_eq(X509_get0_pubkey(device), device_key) == 1 &&
                X509_check_ca(root) == 1 && X509_check_ca(device) == 0 &&
                syncplay_plist_string(body, size, "HostID", host_id, capacity) == 0 &&
                strstr(body, "<string>Pair</string>") != NULL &&
                strstr(body, "PrivateKey") == NULL;
        if (valid) {
            EVP_PKEY_free(trusted_root);
            trusted_root = X509_get_pubkey(root);
        }
    }
    X509_free(root);
    X509_free(host);
    X509_free(device);
    return valid;
}

/* For a record made by an earlier process: trust the root it saved. */
static void load_trusted_root(void)
{
    static char text[65536];
    const char *path = getenv("SYNCPLAY_FAKE_TRUSTED_RECORD");
    FILE *file;

    if (path == NULL)
        path = getenv("SYNCPLAY_PAIR_RECORD");
    size_t size;
    X509 *root;

    if (trusted_root != NULL || path == NULL || (file = fopen(path, "rb")) == NULL)
        return;
    size = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    text[size] = '\0';
    root = request_certificate(text, size, "RootCertificate");
    if (root != NULL)
        trusted_root = X509_get_pubkey(root);
    X509_free(root);
}

/* TLS client certificates must carry the paired root key. */
static int verify_client(int preverified, X509_STORE_CTX *store)
{
    X509 *certificate = X509_STORE_CTX_get_current_cert(store);

    (void)preverified;
    if (certificate == NULL || trusted_root == NULL)
        return 0;
    return EVP_PKEY_eq(X509_get0_pubkey(certificate), trusted_root) == 1;
}

static SSL_CTX *device_tls_context(void)
{
    X509 *certificate;
    X509_NAME *name;

    if (server_context != NULL)
        return server_context;
    if (device_public_key_pem() == NULL)
        return NULL;
    certificate = X509_new();
    name = X509_NAME_new();
    if (certificate == NULL || name == NULL || X509_set_version(certificate, 2) != 1 ||
        X509_set_issuer_name(certificate, name) != 1 || X509_set_subject_name(certificate, name) != 1 ||
        X509_gmtime_adj(X509_getm_notBefore(certificate), 0) == NULL ||
        X509_gmtime_adj(X509_getm_notAfter(certificate), 86400) == NULL ||
        X509_set_pubkey(certificate, device_key) != 1 ||
        X509_sign(certificate, device_key, EVP_sha256()) <= 0) {
        X509_free(certificate);
        X509_NAME_free(name);
        return NULL;
    }
    X509_NAME_free(name);
    server_context = SSL_CTX_new(TLS_server_method());
    if (server_context != NULL) {
        /* TLS 1.0 stays possible for the legacy client build; tls12only
         * refuses it as a current iPhone might. */
        SSL_CTX_set_security_level(server_context, 0);
        SSL_CTX_set_min_proto_version(server_context, strcmp(scenario(), "tls12only") == 0
                                                          ? TLS1_2_VERSION : TLS1_VERSION);
        SSL_CTX_set_cipher_list(server_context, "ALL:@SECLEVEL=0");
        SSL_CTX_set_verify(server_context, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                           verify_client);
        if (SSL_CTX_use_certificate(server_context, certificate) != 1 ||
            SSL_CTX_use_PrivateKey(server_context, device_key) != 1) {
            SSL_CTX_free(server_context);
            server_context = NULL;
        }
    }
    X509_free(certificate);
    return server_context;
}

static void start_tls(struct fake_conn *conn)
{
    SSL_CTX *context = device_tls_context();

    load_trusted_root();
    conn->ssl = context != NULL ? SSL_new(context) : NULL;
    if (conn->ssl == NULL)
        return;
    SSL_set_bio(conn->ssl, BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
    BIO_set_mem_eof_return(SSL_get_rbio(conn->ssl), -1);
    SSL_set_accept_state(conn->ssl);
    conn->handshake_done = 0;
}

static void end_tls(struct fake_conn *conn)
{
    SSL_free(conn->ssl);
    conn->ssl = NULL;
    conn->handshake_done = 0;
}

static void device_reply(struct fake_conn *conn, const char *entries)
{
    static char xml[8192];
    static uint8_t message[8200];
    int length = snprintf(xml, sizeof(xml), "<?xml version=\"1.0\"?>\n<plist version=\"1.0\">\n"
                          "<dict>\n%s</dict>\n</plist>\n", entries);
    size_t half;

    if (length <= 0 || (size_t)length >= sizeof(xml))
        return;
    message[0] = (uint8_t)(length >> 24);
    message[1] = (uint8_t)(length >> 16);
    message[2] = (uint8_t)(length >> 8);
    message[3] = (uint8_t)length;
    memcpy(message + 4, xml, (size_t)length);
    if (conn->ssl != NULL) {
        if (SSL_write(conn->ssl, message, length + 4) == length + 4)
            device_flush_tls(conn);
        return;
    }
    /* Split plaintext replies over two segments to exercise reassembly. */
    half = ((size_t)length + 4) / 2;
    device_send_tcp(conn, SYNCPLAY_TCP_ACK, message, half);
    device_send_tcp(conn, SYNCPLAY_TCP_ACK, message + half, (size_t)length + 4 - half);
}

static void device_answer_pair(struct fake_conn *conn, const char *body, size_t size)
{
    static char entries[4096];
    char host_id[64];
    const char *error = NULL;

    pair_requests++;
    if (strcmp(scenario(), "pairdeny") == 0)
        error = "UserDeniedPairing";
    else if (strcmp(scenario(), "pairtimeout") == 0)
        error = "PairingDialogResponsePending";
    else if (strcmp(scenario(), "pairlocked") == 0 && pair_requests == 1)
        error = "PasswordProtected";
    else if (pair_requests < 3)
        error = "PairingDialogResponsePending";
    else if (!pair_request_valid(body, size, host_id, sizeof(host_id)))
        error = "InvalidPairRecord";
    if (error != NULL) {
        snprintf(entries, sizeof(entries), "<key>Error</key>\n<string>%s</string>\n"
                 "<key>Request</key>\n<string>Pair</string>\n", error);
    } else {
        snprintf(paired_host, sizeof(paired_host), "%s", host_id);
        snprintf(entries, sizeof(entries), "<key>EscrowBag</key>\n<data>\nAAECAwQFBgcICQoLDA0ODxAREhM=\n"
                 "</data>\n<key>Request</key>\n<string>Pair</string>\n");
    }
    device_reply(conn, entries);
}

static void device_answer_lockdown(struct fake_conn *conn)
{
    static char entries[4096];
    static char body[32768];
    char request[64], key[64], value[128];
    long size;

    while ((size = syncplay_lockdown_message_size(conn->request, conn->request_size,
                                                  sizeof(conn->request))) > 0) {
        memcpy(body, conn->request + 4, (size_t)size);
        body[size] = '\0';
        memmove(conn->request, conn->request + 4 + size, conn->request_size - 4 - (size_t)size);
        conn->request_size -= 4 + (size_t)size;
        if (syncplay_plist_string(body, (size_t)size, "Request", request, sizeof(request)) != 0)
            request[0] = '\0';
        if (syncplay_plist_string(body, (size_t)size, "Key", key, sizeof(key)) != 0)
            key[0] = '\0';
        if (strcmp(request, "QueryType") == 0) {
            device_reply(conn, "<key>Request</key><string>QueryType</string>"
                               "<key>Type</key><string>com.apple.mobile.lockdown</string>\n");
        } else if (strcmp(request, "GetValue") == 0 && strcmp(key, "DevicePublicKey") == 0) {
            const char *pem = device_public_key_pem();
            char base64[3000];

            if (pem == NULL ||
                syncplay_base64_encode((const uint8_t *)pem, strlen(pem), base64, sizeof(base64)) == 0)
                return;
            snprintf(entries, sizeof(entries), "<key>Key</key>\n<string>DevicePublicKey</string>\n"
                     "<key>Request</key>\n<string>GetValue</string>\n"
                     "<key>Value</key>\n<data>\n%.68s\n%s\n</data>\n", base64, base64 + 68);
            device_reply(conn, entries);
        } else if (strcmp(request, "GetValue") == 0 && strcmp(key, "WiFiAddress") == 0 &&
                   strcmp(scenario(), "pairbadwifi") == 0) {
            /* pairbadwifi: a value the record builder rejects. */
            device_reply(conn, "<key>Key</key><string>WiFiAddress</string>"
                               "<key>Request</key><string>GetValue</string>"
                               "<key>Value</key><string>not-a-mac</string>\n");
        } else if (strcmp(request, "GetValue") == 0 && strcmp(key, "WiFiAddress") == 0) {
            device_reply(conn, "<key>Key</key><string>WiFiAddress</string>"
                               "<key>Request</key><string>GetValue</string>"
                               "<key>Value</key><string>02:00:00:00:00:02</string>\n");
        } else if (strcmp(request, "GetValue") == 0) {
            device_reply(conn, conn->handshake_done
                                   ? "<key>Key</key><string>ProductVersion</string>"
                                     "<key>Request</key><string>GetValue</string>"
                                     "<key>Value</key><string>18.1-tls</string>\n"
                                   : "<key>Key</key><string>ProductVersion</string>"
                                     "<key>Request</key><string>GetValue</string>"
                                     "<key>Value</key><string>18.1</string>\n");
        } else if (strcmp(request, "SetValue") == 0 && strcmp(key, "UntrustedHostBUID") == 0) {
            device_reply(conn, "<key>Key</key><string>UntrustedHostBUID</string>"
                               "<key>Request</key><string>SetValue</string>\n");
        } else if (strcmp(request, "Pair") == 0) {
            device_answer_pair(conn, body, (size_t)size);
        } else if (strcmp(request, "StartSession") == 0) {
            const char *known = getenv("SYNCPLAY_FAKE_PAIRED_HOST");

            if (syncplay_plist_string(body, (size_t)size, "HostID", value, sizeof(value)) == 0 &&
                ((paired_host[0] != '\0' && strcmp(value, paired_host) == 0) ||
                 (known != NULL && strcmp(value, known) == 0))) {
                device_reply(conn, "<key>EnableSessionSSL</key>\n<true/>\n"
                                   "<key>Request</key><string>StartSession</string>"
                                   "<key>SessionID</key><string>F00D-SESSION</string>\n");
                /* The rest of this connection is TLS. */
                start_tls(conn);
            } else {
                device_reply(conn, "<key>Error</key><string>InvalidHostID</string>"
                                   "<key>Request</key><string>StartSession</string>\n");
            }
        } else if (strcmp(request, "StartService") == 0 && conn->handshake_done &&
                   strstr(body, "<string>com.apple.carkit.service</string>") != NULL) {
            if (strcmp(scenario(), "carkitrefuse") == 0) {
                device_reply(conn, "<key>Error</key><string>InvalidService</string>"
                                   "<key>Request</key><string>StartService</string>\n");
            } else {
                snprintf(entries, sizeof(entries),
                         "<key>EnableServiceSSL</key>\n<%s/>\n<key>Port</key>\n<integer>%d</integer>\n"
                         "<key>Request</key><string>StartService</string>"
                         "<key>Service</key><string>com.apple.carkit.service</string>\n",
                         strcmp(scenario(), "carkitplain") == 0 ? "false" : "true", CARKIT_PORT);
                carkit_started = 1;
                device_reply(conn, entries);
            }
        } else {
            device_reply(conn, "<key>Error</key><string>UnknownRequest</string>\n");
        }
    }
}

/* The iPhone side of the wired iAP2 link on carkit (revision 16): echo the
 * detect sequence, answer the accessory's SYN with SYN+ACK and zero
 * retransmissions and acknowledgements, and once our SYN is acknowledged
 * send a RequestAuthenticationCertificate (0xAA00) control message.
 * Scenario iap2silent never answers the SYN. */
static int iap2_peer_synced;
static int iap2_peer_sent;

static void device_tls_send(struct fake_conn *conn, const uint8_t *bytes, size_t size)
{
    if (SSL_write(conn->ssl, bytes, (int)size) == (int)size)
        device_flush_tls(conn);
}

static void device_iap2_frame(struct fake_conn *conn, uint8_t control, uint8_t sequence,
                              uint8_t acknowledgement, uint8_t session, const uint8_t *payload,
                              size_t size)
{
    struct syncplay_iap2_frame frame;
    uint8_t bytes[256];
    size_t written;

    frame.control = control;
    frame.sequence = sequence;
    frame.acknowledgement = acknowledgement;
    frame.session = session;
    frame.payload = payload;
    frame.payload_size = size;
    written = syncplay_iap2_encode_frame(&frame, bytes, sizeof(bytes));
    if (written > 0)
        device_tls_send(conn, bytes, written);
}

/* Identification (revision 17). The fake checks the accessory's
 * IdentificationInformation, then answers by scenario: accepted (default,
 * followed by RequestAuthenticationCertificate), identretry (CarPlay pair
 * rejected once, accepted without it), identrefuse (name rejected) or
 * identsilent (no answer). */
static uint8_t iap2_peer_sequence;
static unsigned identification_count;

static int identification_valid(const struct syncplay_iap2_message *message, int carplay_expected)
{
    struct syncplay_iap2_parameter parameter, inner;
    size_t offset = 0, inner_offset;
    int strings = 0, interface_three = 0, carplay_listed = 0;

    while (syncplay_iap2_parameter_next(message->parameters, message->parameters_size, &offset,
                                        &parameter) == 1) {
        size_t i;

        if (parameter.id <= 5 && parameter.size > 1 && parameter.data[parameter.size - 1] == 0)
            strings++;
        if (parameter.id == 6) {
            for (i = 0; i + 1 < parameter.size; i += 2) {
                if (parameter.data[i] == 0x43 && parameter.data[i + 1] == 0x01)
                    carplay_listed = 1;
            }
        }
        if (parameter.id == 16) {
            inner_offset = 0;
            while (syncplay_iap2_parameter_next(parameter.data, parameter.size, &inner_offset,
                                                &inner) == 1) {
                if (inner.id == 3 && inner.size == 1 && inner.data[0] == 3)
                    interface_three = 1;
            }
        }
    }
    return strings == 6 && interface_three && carplay_listed == carplay_expected;
}

static void device_iap2_reply(struct fake_conn *conn, uint8_t acknowledgement,
                              const uint8_t *message, size_t size)
{
    iap2_peer_sequence++;
    device_iap2_frame(conn, 0x40, iap2_peer_sequence, acknowledgement, 10, message, size);
}

/* The CarPlay USB network (revision 20). After a valid CarPlayStartSession
 * (fe80::2, port 7000) on an NCM interface the accessory has activated, the
 * fake iPhone sends an MLDv2 report, an mDNS packet and a neighbour
 * solicitation for fe80::2. When the accessory answers with a correct
 * neighbour advertisement (checked independently, checksum included) it
 * opens TCP to port 7000 with a SYN. Scenarios: ncmsilent (no traffic) and
 * ncmnoconnect (no SYN). */
struct ncm_block {
    size_t size;
    uint8_t bytes[640];
};

static struct ncm_block ncm_tx[96];
static unsigned ncm_tx_count;
static uint16_t ncm_tx_sequence;
static int start_session_valid;
static unsigned advertisements_valid;
static const uint8_t phone_mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t phone_ip[16] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
static const uint8_t head_unit_ip[16] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2 };
/* Revision 23: configuration 6 as raw bytes for GET_DESCRIPTOR, with the
 * interface names and a CDC Ethernet functional descriptor whose
 * iMACAddress string gives the head unit's MAC. Scenario nomac leaves
 * iMACAddress at 0, so the accessory falls back to 02:00:00:00:00:02. */
static const char iphone_host_mac_text[] = "36A1B2C3D4E5";
static const uint8_t iphone_host_mac[6] = { 0x36, 0xa1, 0xb2, 0xc3, 0xd4, 0xe5 };
static const uint8_t fallback_host_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };

static const uint8_t *expected_host_mac(void)
{
    return strcmp(scenario(), "nomac") == 0 ? fallback_host_mac : iphone_host_mac;
}


static void ncm_queue_frame(const uint8_t *destination_mac, const uint8_t *destination_ip,
                            uint8_t next, const uint8_t *payload, size_t payload_size)
{
    uint8_t frame[600];
    size_t size;

    if (ncm_tx_count >= sizeof(ncm_tx) / sizeof(ncm_tx[0]) || payload_size > 520) {
        fprintf(stderr, "fake: NCM transmit queue full\n");
        return;
    }
    memcpy(frame, destination_mac, 6);
    memcpy(frame + 6, phone_mac, 6);
    frame[12] = 0x86;
    frame[13] = 0xdd;
    memset(frame + 14, 0, 40);
    frame[14] = 0x60;
    frame[18] = (uint8_t)(payload_size >> 8);
    frame[19] = (uint8_t)payload_size;
    frame[20] = next;
    frame[21] = 255;
    memcpy(frame + 22, phone_ip, 16);
    memcpy(frame + 38, destination_ip, 16);
    memcpy(frame + 54, payload, payload_size);
    size = syncplay_ntb16_build(frame, 54 + payload_size, ncm_tx_sequence++, 512,
                                ncm_tx[ncm_tx_count].bytes, sizeof(ncm_tx[0].bytes));
    if (size > 0)
        ncm_tx[ncm_tx_count++].size = size;
}

static void ncm_start_traffic(void)
{
    static const uint8_t multicast_mac[6] = { 0x33, 0x33, 0xff, 0x00, 0x00, 0x02 };
    static const uint8_t mld_mac[6] = { 0x33, 0x33, 0x00, 0x00, 0x00, 0x16 };
    static const uint8_t mdns_mac[6] = { 0x33, 0x33, 0x00, 0x00, 0x00, 0xfb };
    static const uint8_t solicited_node[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0,
                                                0, 0, 0, 1, 0xff, 0, 0, 2 };
    static const uint8_t mld_routers[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0,
                                             0, 0, 0, 0, 0, 0, 0, 0x16 };
    static const uint8_t mdns[16] = { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xfb };
    uint8_t solicitation[24], mld[8], udp[8];

    if (strcmp(scenario(), "ncmsilent") == 0)
        return;
    memset(mld, 0, sizeof(mld));
    mld[0] = 143;
    ncm_queue_frame(mld_mac, mld_routers, 58, mld, sizeof(mld));
    memset(udp, 0, sizeof(udp));
    udp[0] = 0x14;
    udp[1] = 0xe9;
    udp[2] = 0x14;
    udp[3] = 0xe9;
    udp[5] = 8;
    ncm_queue_frame(mdns_mac, mdns, 17, udp, sizeof(udp));
    memset(solicitation, 0, sizeof(solicitation));
    solicitation[0] = 135;
    memcpy(solicitation + 8, head_unit_ip, 16);
    ncm_queue_frame(multicast_mac, solicited_node, 58, solicitation, sizeof(solicitation));
}

/* An independent check of the accessory's advertisement. */
static int advertisement_valid(const uint8_t *frame, size_t size)
{
    const uint8_t *ip = frame + 14, *icmp = frame + 54;
    unsigned long sum = 0;
    size_t i;

    if (size < 86 || memcmp(frame, phone_mac, 6) != 0 || memcmp(frame + 6, expected_host_mac(), 6) != 0 ||
        frame[12] != 0x86 || frame[13] != 0xdd || ip[6] != 58 || ip[7] != 255 || ip[5] != 32 ||
        memcmp(ip + 8, head_unit_ip, 16) != 0 || memcmp(ip + 24, phone_ip, 16) != 0 ||
        icmp[0] != 136 || (icmp[4] & 0x40) == 0 || memcmp(icmp + 8, head_unit_ip, 16) != 0 ||
        icmp[24] != 2 || icmp[25] != 1 || memcmp(icmp + 26, expected_host_mac(), 6) != 0)
        return 0;
    for (i = 8; i < 40; i += 2)
        sum += (unsigned long)((ip[i] << 8) | ip[i + 1]);
    sum += 32 + 58;
    for (i = 0; i < 32; i += 2)
        sum += (unsigned long)((icmp[i] << 8) | icmp[i + 1]);
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return sum == 0xffff;
}

/* Revisions 24 and 25: the fake iPhone's AirPlay connection to port 7000.
 * It sends a checksummed SYN (sequence 1000 from port 49152) and checks the
 * accessory's segments itself, checksum included: the SYN-ACK must
 * acknowledge 1001 and carry MSS 1440. Then it pairs as an AirPlay
 * controller (tests/airplay-controller.c, independent of the accessory's
 * code): POST /pair-setup M1, M3, M5 and POST /pair-verify M1, M3, each
 * response checked (status, CSeq, content type, then the pairing itself),
 * the M1 request sent twice (a retransmission). The accessory's key in M6
 * must equal the 0x4301 public key. After pair-verify, encrypted:
 * POST /auth-setup (the signature must verify with the key of the
 * certificate in the answer, and that certificate must be the 0xAA01 one),
 * the session SETUP (its answer must give timing port 7011, event port
 * 7010 and the enabled features; keepAlivePort 7012 too in apverify, which
 * asks for it), then it connects to the event port and sends one encrypted
 * event request (answer 200 with the event keys), runs the timing exchange
 * on UDP both ways (its request answered with the originate time echoed,
 * the accessory's requests answered), GET /info (a binary plist for an
 * 800x480 display), and a stream SETUP for the main screen (type 110). Its
 * answer must give data port 7020; the fake then connects there and sends
 * the test clip (tests/fixtures/screen-sample.h264, 12 pictures) as an
 * iPhone does: the avcC configuration in clear, then each picture sealed
 * with the screen key, paced by the accessory's acknowledgements. Scenario apnostreams sends POST /feedback
 * (answered 200 with no body) instead of the stream SETUP, and stops. At exit every byte must be acknowledged and the
 * connection reset. Requests go out in segments of at most 400 bytes.
 * Scenarios: apnodata (handshake only), apbadcode (wrong setup code: the
 * accessory must refuse the proof), apauthbad (an /auth-setup body with
 * version 2: the accessory must answer 400 Bad Request), apverify (no pair-setup: pair-verify
 * with the controller saved by an earlier run, the key from 0x4301). */
enum { PHONE_PORT = 49152, PHONE_ISN = 1000, PHONE_SEGMENT = 400 };
static struct {
    int syn_sent, syn_ack_valid, reset_seen, encrypted, step, done, refused_seen;
    uint32_t phone_next, accessory_next, highest_ack;
    uint8_t rx[8192], crx[8192];
    size_t rx_size, crx_size;
    unsigned cseq, syn_acks;
} phone_tcp;
static struct airplay_controller phone_controller;
enum { EVENT_PHONE_PORT = 49153, EVENT_ISN = 5000, PHONE_TIMING_PORT = 50500 };
static struct {
    int syn_sent, established, reset_seen, answered;
    uint32_t phone_next, accessory_next, highest_ack;
    uint8_t rx[4096], crx[4096];
    size_t rx_size, crx_size;
} event_tcp;
static struct {
    int answer_ok, probe_requests;
    uint8_t sent[8];
} phone_timing;
#ifndef SYNCPLAY_FAKE_H264
#define SYNCPLAY_FAKE_H264 "tests/fixtures/screen-sample.h264"
#endif
enum { SCREEN_PHONE_PORT = 49154, SCREEN_ISN = 9000 };
static const uint64_t screen_connection_id = 8861512672873105722ull;
static struct {
    int syn_sent, established, reset_seen;
    uint32_t accessory_next, highest_ack;
    uint8_t data[98304];
    size_t size, sent;
    unsigned units; /* pictures sealed so far (the next counter) */
    int keyframes_answered;
} screen_tcp;
static const struct h264_sample *screen_sample;
static void screen_keyframe(void);
static uint8_t mfi_certificate[2048];
static size_t mfi_certificate_size;
static uint8_t start_session_key[32];
static int start_session_key_valid;

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void set32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

/* RFC 8200 pseudo-header sum plus the segment, folded. */
static unsigned tcp_sum(const uint8_t *source, const uint8_t *destination, const uint8_t *tcp,
                        size_t size)
{
    unsigned long sum = 6 + (unsigned long)size;
    size_t i;

    for (i = 0; i < 16; i += 2)
        sum += (unsigned long)((source[i] << 8) | source[i + 1]) +
               (unsigned long)((destination[i] << 8) | destination[i + 1]);
    for (i = 0; i + 1 < size; i += 2)
        sum += (unsigned long)((tcp[i] << 8) | tcp[i + 1]);
    if (size & 1)
        sum += (unsigned long)(tcp[size - 1] << 8);
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (unsigned)sum;
}

static void tcp_send(uint16_t from, uint16_t to, uint32_t ack, uint8_t flags, uint32_t sequence,
                     const uint8_t *payload, size_t size, int mss)
{
    uint8_t tcp[24 + PHONE_SEGMENT];
    size_t header = mss ? 24 : 20;
    unsigned sum;

    if (size > PHONE_SEGMENT)
        return;
    memset(tcp, 0, header);
    tcp[0] = (uint8_t)(from >> 8);
    tcp[1] = (uint8_t)(from & 0xff);
    tcp[2] = (uint8_t)(to >> 8);
    tcp[3] = (uint8_t)(to & 0xff);
    set32(tcp + 4, sequence);
    set32(tcp + 8, (flags & 0x10) ? ack : 0);
    tcp[12] = (uint8_t)((header / 4) << 4);
    tcp[13] = flags;
    tcp[14] = 0xff;
    tcp[15] = 0xff;
    if (mss) {
        tcp[20] = 2;
        tcp[21] = 4;
        tcp[22] = 0x05; /* 1440 */
        tcp[23] = 0xa0;
    }
    if (size > 0)
        memcpy(tcp + header, payload, size);
    sum = tcp_sum(phone_ip, head_unit_ip, tcp, header + size);
    tcp[16] = (uint8_t)(~sum >> 8);
    tcp[17] = (uint8_t)~sum;
    ncm_queue_frame(expected_host_mac(), head_unit_ip, 6, tcp, header + size);
}

static void phone_send_tcp(uint8_t flags, uint32_t sequence, const uint8_t *payload, size_t size,
                           int mss)
{
    tcp_send(PHONE_PORT, 7000, phone_tcp.accessory_next, flags, sequence, payload, size, mss);
}

/* Send bytes as segments from phone_next. */
static void phone_send_bytes(const uint8_t *data, size_t size)
{
    size_t done = 0;

    while (done < size) {
        size_t n = size - done > PHONE_SEGMENT ? PHONE_SEGMENT : size - done;

        phone_send_tcp(0x18, phone_tcp.phone_next, data + done, n, 0);
        phone_tcp.phone_next += (uint32_t)n;
        done += n;
    }
}

/* One RTSP request, encrypted after pair-verify. */
static void phone_request(const char *method, const char *path, const uint8_t *body, size_t size)
{
    uint8_t message[1400], sealed[1500];
    const char *type = strcmp(path, "/auth-setup") == 0 ? "application/octet-stream"
                                                       : "application/x-apple-binary-plist";
    int head = snprintf((char *)message, sizeof(message),
                        "%s %s RTSP/1.0\r\nX-Apple-AbsoluteTime: 786000000\r\n"
                        "X-Apple-HKP: 3\r\nX-Apple-Client-Name: Fake iPhone\r\n"
                        "X-Apple-Client-ID: 0123456789ABCDEF\r\nContent-Length: %lu\r\n"
                        "Content-Type: %s\r\nCSeq: %u\r\n"
                        "User-Agent: AirPlay/950.7.1\r\n\r\n",
                        method, path, (unsigned long)size, type, ++phone_tcp.cseq);
    size_t total;

    if (head <= 0 || (size_t)head + size > sizeof(message))
        return;
    if (size > 0)
        memcpy(message + head, body, size);
    total = (size_t)head + size;
    if (phone_tcp.encrypted) {
        total = controller_encrypt(&phone_controller, message, total, sealed, sizeof(sealed));
        phone_send_bytes(sealed, total);
    } else {
        phone_send_bytes(message, total);
    }
}

/* Request bodies: 0 the /info qualifier, 1 a stream SETUP, 2 the session
 * SETUP (the keys the iPhone sent in r26, with values the probe must never
 * print), 3 an event request. */
static size_t phone_plist(uint8_t *out, size_t capacity, int kind)
{
    static struct syncplay_bplist p;
    int root, list;

    syncplay_bplist_init(&p);
    root = syncplay_bplist_dict(&p, -1, NULL);
    if (kind == 0) {
        list = syncplay_bplist_array(&p, root, "qualifier");
        syncplay_bplist_string(&p, list, NULL, "txtAirPlay");
    } else if (kind == 2) {
        syncplay_bplist_bool(&p, root, "statsCollectionEnabled", 0);
        syncplay_bplist_bool(&p, root, "updateSessionRequest", 0);
        list = syncplay_bplist_array(&p, root, "features");
        syncplay_bplist_string(&p, list, NULL, "iAPChannel");
        syncplay_bplist_string(&p, root, "osName", "iPhone OS");
        syncplay_bplist_string(&p, root, "sessionUUID", "0FA4E7C2-0000-4000-8000-00000000BEEF");
        syncplay_bplist_int(&p, root, "timingPort", PHONE_TIMING_PORT);
        syncplay_bplist_string(&p, root, "model", "iPhone99,9");
        syncplay_bplist_string(&p, root, "name", "Fake iPhone");
        syncplay_bplist_string(&p, root, "macAddress", "02:11:22:33:44:55");
        if (strcmp(scenario(), "apverify") == 0)
            syncplay_bplist_bool(&p, root, "keepAliveLowPower", 1);
    } else if (kind == 3) {
        syncplay_bplist_string(&p, root, "type", "fakeEvent");
    } else {
        int screen;

        list = syncplay_bplist_array(&p, root, "streams");
        screen = syncplay_bplist_dict(&p, list, NULL);
        syncplay_bplist_int(&p, screen, "streamConnectionID", (int64_t)screen_connection_id);
        syncplay_bplist_int(&p, screen, "latencyMs", 75);
        syncplay_bplist_int(&p, screen, "type", 110);
        syncplay_bplist_string(&p, screen, "uuid", "e5f7a68d-7b0f-4305-984b-974f677a150b");
    }
    return syncplay_bplist_write(&p, root, out, capacity);
}

static void phone_check_auth_setup(const uint8_t *body, size_t size)
{
    const uint8_t *certificate = NULL;
    size_t certificate_size = 0;

    if (controller_auth_setup_check(&phone_controller, body, size, &certificate,
                                    &certificate_size) != 0)
        fprintf(stderr, "fake: the auth-setup signature does not verify\n");
    else if (certificate_size != mfi_certificate_size ||
             memcmp(certificate, mfi_certificate, certificate_size) != 0)
        fprintf(stderr, "fake: the auth-setup certificate is not the 0xAA01 one\n");
}

static void phone_check_info(const uint8_t *body, size_t size)
{
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v, d;
    uint64_t index;
    int ok = syncplay_bplist_open(&r, body, size) == 0 &&
             syncplay_bplist_get(&r, r.top, &root) == 0 &&
             syncplay_bplist_lookup(&r, &root, "displays", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.type == 'a' && v.count == 1 &&
             syncplay_bplist_child(&r, &v, 0, &index) == 0 &&
             syncplay_bplist_get(&r, index, &d) == 0 &&
             syncplay_bplist_lookup(&r, &d, "widthPixels", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.integer == 800 &&
             syncplay_bplist_lookup(&r, &d, "heightPixels", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.integer == 480 &&
             syncplay_bplist_lookup(&r, &root, "hidDevices", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.count == 4 &&
             syncplay_bplist_lookup(&r, &root, "deviceID", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.type == 's' && v.count == 17;

    if (!ok)
        fprintf(stderr, "fake: the /info plist is not the expected one\n");
}

static void phone_check_session_setup(const uint8_t *body, size_t size)
{
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v;
    uint64_t index;
    int keep_alive = strcmp(scenario(), "apverify") == 0;
    int ok = syncplay_bplist_open(&r, body, size) == 0 &&
             syncplay_bplist_get(&r, r.top, &root) == 0 &&
             root.count == (uint64_t)(keep_alive ? 4 : 3) &&
             syncplay_bplist_lookup(&r, &root, "timingPort", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.integer == 7011 &&
             syncplay_bplist_lookup(&r, &root, "eventPort", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.integer == 7010 &&
             syncplay_bplist_lookup(&r, &root, "enabledFeatures", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.type == 'a' && v.count == 2 &&
             (!keep_alive || (syncplay_bplist_lookup(&r, &root, "keepAlivePort", &index) == 0 &&
                              syncplay_bplist_get(&r, index, &v) == 0 && v.integer == 7012));

    if (!ok)
        fprintf(stderr, "fake: the session SETUP answer is not the expected one\n");
}

static void event_send_tcp(uint8_t flags, uint32_t sequence, const uint8_t *payload, size_t size,
                           int mss)
{
    tcp_send(EVENT_PHONE_PORT, 7010, event_tcp.accessory_next, flags, sequence, payload, size,
             mss);
}

/* An RFC 768 checksum over the IPv6 pseudo-header, written independently
 * of core/ncm.c. */
static unsigned udp_sum(const uint8_t *source, const uint8_t *destination, const uint8_t *udp,
                        size_t size)
{
    unsigned long sum = 17 + (unsigned long)size;
    size_t i;

    for (i = 0; i < 16; i += 2)
        sum += (unsigned long)((source[i] << 8) | source[i + 1]) +
               (unsigned long)((destination[i] << 8) | destination[i + 1]);
    for (i = 0; i + 1 < size; i += 2)
        sum += (unsigned long)((udp[i] << 8) | udp[i + 1]);
    if (size & 1)
        sum += (unsigned long)(udp[size - 1] << 8);
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (unsigned)sum;
}

static void phone_send_udp(uint16_t to, const uint8_t payload[32])
{
    uint8_t udp[8 + 32];
    unsigned sum;

    udp[0] = (uint8_t)(PHONE_TIMING_PORT >> 8);
    udp[1] = (uint8_t)PHONE_TIMING_PORT;
    udp[2] = (uint8_t)(to >> 8);
    udp[3] = (uint8_t)to;
    udp[4] = 0;
    udp[5] = sizeof(udp);
    udp[6] = udp[7] = 0;
    memcpy(udp + 8, payload, 32);
    sum = udp_sum(phone_ip, head_unit_ip, udp, sizeof(udp));
    udp[6] = (uint8_t)(~sum >> 8);
    udp[7] = (uint8_t)~sum;
    ncm_queue_frame(expected_host_mac(), head_unit_ip, 17, udp, sizeof(udp));
}

/* After the session SETUP: the event connection and our timing request. */
static void phone_start_session(void)
{
    uint8_t request[32] = { 0x80, 210, 0, 7 };

    event_tcp.syn_sent = 1;
    event_send_tcp(0x02, EVENT_ISN, NULL, 0, 1);
    memcpy(phone_timing.sent, "\xe8\x74\x67\x00\x12\x34\x56\x78", 8);
    memcpy(request + 24, phone_timing.sent, 8);
    phone_send_udp(7011, request);
}

/* Returns 1 when frame is UDP from the accessory's timing port to ours. */
static int phone_on_udp(const uint8_t *frame, size_t size)
{
    const uint8_t *ip = frame + 14, *udp = frame + 54;
    uint8_t answer[32];

    if (size < 62 || frame[12] != 0x86 || frame[13] != 0xdd || ip[6] != 17 ||
        ((udp[2] << 8) | udp[3]) != PHONE_TIMING_PORT)
        return 0;
    if (((udp[0] << 8) | udp[1]) != 7011 || ((udp[4] << 8) | udp[5]) != 40 ||
        (size_t)((ip[4] << 8) | ip[5]) != 40 || size < 94 || (udp[6] == 0 && udp[7] == 0) ||
        udp_sum(ip + 8, ip + 24, udp, 40) != 0xffff || memcmp(ip + 24, phone_ip, 16) != 0 ||
        udp[8] != 0x80 || udp[10] != 0 || udp[11] != 7) {
        fprintf(stderr, "fake: malformed timing datagram from the accessory\n");
        return 1;
    }
    if (udp[9] == 211) {
        if (memcmp(udp + 16, phone_timing.sent, 8) != 0)
            fprintf(stderr, "fake: the timing answer does not echo our transmit time\n");
        else
            phone_timing.answer_ok = 1;
    } else if (udp[9] == 210) {
        /* Our clock 1.5 s ahead, answered at once (revision 29: r27 claimed
         * 1 ms inside, more than the in-process round trip can take, which
         * made the probe's round trip negative). */
        uint64_t sent = 0, received;
        int i;

        for (i = 0; i < 8; i++)
            sent = (sent << 8) | udp[32 + i];
        received = sent + ((uint64_t)3 << 31);
        memset(answer, 0, sizeof(answer));
        answer[0] = 0x80;
        answer[1] = 211;
        answer[3] = 7;
        memcpy(answer + 8, udp + 32, 8);
        for (i = 0; i < 8; i++) {
            answer[16 + i] = (uint8_t)(received >> (56 - 8 * i));
            answer[24 + i] = (uint8_t)(received >> (56 - 8 * i));
        }
        phone_timing.probe_requests++;
        phone_send_udp(7011, answer);
    } else {
        fprintf(stderr, "fake: unexpected timing packet type\n");
    }
    return 1;
}

/* The event connection from port 49153 to the accessory's 7010. */
/* Revision 30: the accessory also sends commands on the event channel
 * (touch reports, key frame requests). Each is checked, written to
 * SYNCPLAY_FAKE_LIVE_OUT.commands when set ("hidSendReport <uuid> <hex>" or
 * "forceKeyFrame <uuid>") and answered 200 with its CSeq. */
static void event_command_seen(const uint8_t *body, size_t size, const char *cseq)
{
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v;
    uint8_t message[200], sealed[260];
    char line[200], type[32] = "", uuid[64] = "";
    uint64_t index;
    size_t total, i;
    int head;

    if (syncplay_bplist_open(&r, body, size) != 0 || syncplay_bplist_get(&r, r.top, &root) != 0 ||
        root.type != 'd' || syncplay_bplist_lookup(&r, &root, "type", &index) != 0 ||
        syncplay_bplist_get(&r, index, &v) != 0 || v.type != 's' || v.count >= sizeof(type)) {
        fprintf(stderr, "fake: unreadable command from the accessory\n");
        return;
    }
    memcpy(type, v.payload, v.count);
    line[0] = '\0';
    if (strcmp(type, "hidSendReport") == 0 &&
        syncplay_bplist_lookup(&r, &root, "uuid", &index) == 0 &&
        syncplay_bplist_get(&r, index, &v) == 0 && v.type == 's' && v.count < sizeof(uuid)) {
        size_t at;

        memcpy(uuid, v.payload, v.count);
        if (syncplay_bplist_lookup(&r, &root, "hidReport", &index) == 0 &&
            syncplay_bplist_get(&r, index, &v) == 0 && v.type == 'D' && v.count == 12) {
            at = (size_t)snprintf(line, sizeof(line), "hidSendReport %s ", uuid);
            for (i = 0; i < 12; i++)
                at += (size_t)snprintf(line + at, sizeof(line) - at, "%02x", v.payload[i]);
        }
    } else if (strcmp(type, "forceKeyFrame") == 0 &&
               syncplay_bplist_lookup(&r, &root, "params", &index) == 0 &&
               syncplay_bplist_get(&r, index, &root) == 0 && root.type == 'd' &&
               syncplay_bplist_lookup(&r, &root, "uuid", &index) == 0 &&
               syncplay_bplist_get(&r, index, &v) == 0 && v.type == 's' &&
               v.count < sizeof(uuid)) {
        memcpy(uuid, v.payload, v.count);
        snprintf(line, sizeof(line), "forceKeyFrame %s", uuid);
        /* Revision 32: an iPhone answers with a new IDR; the fake sends
         * the clip's last group of pictures again. */
        screen_keyframe();
    }
    if (line[0] == '\0') {
        fprintf(stderr, "fake: unexpected command %s from the accessory\n", type);
        return;
    }
#ifdef SYNCPLAY_FAKE_LIVE_OUT
    {
        static int opened;
        FILE *f = fopen(SYNCPLAY_FAKE_LIVE_OUT ".commands", opened++ ? "a" : "w");

        if (f != NULL) {
            fprintf(f, "%s\n", line);
            fclose(f);
        }
    }
#endif
    head = snprintf((char *)message, sizeof(message),
                    "RTSP/1.0 200 OK\r\nCSeq: %s\r\nContent-Length: 0\r\n\r\n", cseq);
    total = controller_event_encrypt(&phone_controller, message, (size_t)head, sealed,
                                     sizeof(sealed));
    event_send_tcp(0x18, event_tcp.phone_next, sealed, total, 0);
    event_tcp.phone_next += (uint32_t)total;
}

static void event_messages(void)
{
    for (;;) {
        char *text = (char *)event_tcp.rx, *end = strstr(text, "\r\n\r\n"), *v;
        size_t head, length = 0, total;
        char cseq[16] = "0";

        if (end == NULL)
            return;
        head = (size_t)(end - text) + 4;
        if ((v = strstr(text, "\r\nContent-Length: ")) != NULL && v < end)
            length = (size_t)strtoul(v + 18, NULL, 10);
        if ((v = strstr(text, "\r\nCSeq: ")) != NULL && v < end)
            snprintf(cseq, sizeof(cseq), "%.*s", (int)strcspn(v + 8, "\r"), v + 8);
        total = head + length;
        if (event_tcp.rx_size < total)
            return;
        if (strncmp(text, "RTSP/1.0 200 OK\r\n", 17) == 0) {
            if (strcmp(cseq, "1") != 0 || length != 0)
                fprintf(stderr, "fake: unexpected event response\n");
            else
                event_tcp.answered = 1;
        } else if (strncmp(text, "POST /command RTSP/1.0\r\n", 24) == 0 &&
                   strstr(text, "\r\nContent-Type: application/x-apple-binary-plist\r\n") != NULL) {
            event_command_seen(event_tcp.rx + head, length, cseq);
        } else {
            fprintf(stderr, "fake: unexpected event message from the accessory\n");
        }
        memmove(event_tcp.rx, event_tcp.rx + total, event_tcp.rx_size - total);
        event_tcp.rx_size -= total;
        event_tcp.rx[event_tcp.rx_size] = 0;
    }
}

static int event_on_tcp(const uint8_t *frame, size_t size)
{
    const uint8_t *ip = frame + 14, *tcp = frame + 54;
    size_t length = (size_t)((ip[4] << 8) | ip[5]), header = (size_t)(tcp[12] >> 4) * 4;
    uint8_t flags = tcp[13];
    uint32_t sequence = get32(tcp + 4);

    if (length + 54 > size || length < 20 || header < 20 || header > length ||
        ((tcp[2] << 8) | tcp[3]) != EVENT_PHONE_PORT ||
        tcp_sum(ip + 8, ip + 24, tcp, length) != 0xffff) {
        fprintf(stderr, "fake: malformed event segment from the accessory\n");
        return 1;
    }
    if (flags & 0x04) {
        if (sequence != event_tcp.accessory_next && event_tcp.established)
            fprintf(stderr, "fake: event reset with an unexpected sequence number\n");
        event_tcp.reset_seen = 1;
        return 1;
    }
    if ((flags & 0x12) == 0x12) {
        uint8_t message[400], sealed[460], body[64];
        size_t n, total;
        int head;

        if (get32(tcp + 8) != EVENT_ISN + 1 || event_tcp.established)
            return 1;
        event_tcp.established = 1;
        event_tcp.accessory_next = sequence + 1;
        event_tcp.phone_next = event_tcp.highest_ack = EVENT_ISN + 1;
        event_send_tcp(0x10, event_tcp.phone_next, NULL, 0, 0);
        controller_event_keys(&phone_controller);
        n = phone_plist(body, sizeof(body), 3);
        head = snprintf((char *)message, sizeof(message),
                        "POST /command RTSP/1.0\r\nContent-Length: %lu\r\n"
                        "Content-Type: application/x-apple-binary-plist\r\nCSeq: 1\r\n\r\n",
                        (unsigned long)n);
        memcpy(message + head, body, n);
        total = controller_event_encrypt(&phone_controller, message, (size_t)head + n, sealed,
                                         sizeof(sealed));
        event_send_tcp(0x18, event_tcp.phone_next, sealed, total, 0);
        event_tcp.phone_next += (uint32_t)total;
        return 1;
    }
    if (!(flags & 0x10) || !event_tcp.established) {
        fprintf(stderr, "fake: event segment without ACK\n");
        return 1;
    }
    if (get32(tcp + 8) - event_tcp.highest_ack < 0x80000000u)
        event_tcp.highest_ack = get32(tcp + 8);
    if (length > header && sequence == event_tcp.accessory_next) {
        size_t plain = 0;
        long used;

        event_tcp.accessory_next += (uint32_t)(length - header);
        event_send_tcp(0x10, event_tcp.phone_next, NULL, 0, 0);
        if (length - header > sizeof(event_tcp.crx) - event_tcp.crx_size)
            return 1;
        memcpy(event_tcp.crx + event_tcp.crx_size, tcp + header, length - header);
        event_tcp.crx_size += length - header;
        used = controller_event_decrypt(&phone_controller, event_tcp.crx, event_tcp.crx_size,
                                        event_tcp.rx + event_tcp.rx_size,
                                        sizeof(event_tcp.rx) - event_tcp.rx_size - 1, &plain);
        if (used < 0) {
            fprintf(stderr, "fake: the accessory's event frame does not decrypt\n");
            return 1;
        }
        memmove(event_tcp.crx, event_tcp.crx + used, event_tcp.crx_size - (size_t)used);
        event_tcp.crx_size -= (size_t)used;
        event_tcp.rx_size += plain;
        event_tcp.rx[event_tcp.rx_size] = 0;
        event_messages();
    } else if (length > header) {
        event_send_tcp(0x10, event_tcp.phone_next, NULL, 0, 0);
    }
    return 1;
}

#ifdef SYNCPLAY_FAKE_LIVE_OUT
/* Revision 30: once the probe has every picture, the SyncPlay - CarPlay
 * app's requests: GET /start (a fresh live file), three touches, and a
 * video path the probe no longer serves. Each answer's status line and
 * body go to SYNCPLAY_FAKE_LIVE_OUT.app. */
#ifndef SYNCPLAY_LIVE_PORT
#define SYNCPLAY_LIVE_PORT 7100
#endif
static pthread_t live_threads[2];
static int live_threads_started, player_thread_started;

static void live_request(FILE *out, const char *path)
{
    struct sockaddr_in address;
    char request[200], answer[1024];
    size_t have = 0;
    ssize_t got;
    int fd = -1, tries;

    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(SYNCPLAY_LIVE_PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (tries = 0; tries < 50; tries++) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0 && connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0)
            break;
        if (fd >= 0)
            close(fd);
        fd = -1;
        nanosleep(&(struct timespec){ 0, 100000000 }, NULL);
    }
    if (fd < 0) {
        fprintf(out, "%s no_server\n", path);
        return;
    }
    snprintf(request, sizeof(request),
             "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: TestApp/1.0 (fixture)\r\n\r\n", path);
    if (send(fd, request, strlen(request), 0) != (ssize_t)strlen(request))
        fprintf(stderr, "fake: app request not sent\n");
    while (have < sizeof(answer) - 1 && (got = recv(fd, answer + have, sizeof(answer) - 1 - have, 0)) > 0)
        have += (size_t)got;
    answer[have] = '\0';
    close(fd);
    {
        const char *body = strstr(answer, "\r\n\r\n");

        fprintf(out, "%s %.*s|%s", path, (int)strcspn(answer, "\r"), answer,
                body != NULL ? body + 4 : "\n");
        if (body == NULL || body[4] == '\0')
            fprintf(out, "\n");
    }
}

/* Revision 38: the direct player's side of the probe's player port. The
 * app thread connects it before /start; this thread reads the records
 * until the probe closes, and writes SYNCPLAY_FAKE_LIVE_OUT.player:
 * the pictures, whether the first one starts with a delimiter and carries
 * SPS, PPS and an IDR, and the views. */
#ifndef SYNCPLAY_PLAYER_PORT
#define SYNCPLAY_PLAYER_PORT 7101
#endif
static int player_fd = -1;

static void *live_player(void *argument)
{
    static unsigned char buf[1 << 20];
    size_t have = 0;
    unsigned frames = 0, views = 0, first_ok = 0;
    long view[5] = { 0, 0, 0, 0, 0 };
    FILE *out;
    ssize_t got;

    (void)argument;
    while ((got = recv(player_fd, buf + have, sizeof(buf) - have, 0)) > 0) {
        have += (size_t)got;
        while (have >= 8) {
            size_t len = ((size_t)buf[4] << 24) | ((size_t)buf[5] << 16) | ((size_t)buf[6] << 8) | buf[7];
            size_t i;

            if (buf[0] != 'S' || buf[1] != 'P' || len > sizeof(buf) - 8) {
                fprintf(stderr, "fake: bad player record\n");
                have = 0;
                break;
            }
            if (have < 8 + len)
                break;
            if (buf[2] == 'F') {
                if (frames == 0 && len > 5 && buf[8] == 0 && buf[9] == 0 && buf[10] == 0 &&
                    buf[11] == 1 && (buf[12] & 0x1f) == 9) {
                    unsigned seen = 0;

                    for (i = 8; i + 4 < 8 + len; i++)
                        if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1)
                            seen |= 1u << (buf[i + 3] & 0x1f);
                    first_ok = (seen & (1u << 7)) && (seen & (1u << 8)) && (seen & (1u << 5));
                }
                frames++;
            } else if (buf[2] == 'V' && len == 20) {
                for (i = 0; i < 5; i++)
                    view[i] = ((long)buf[8 + 4 * i] << 24) | ((long)buf[9 + 4 * i] << 16) |
                              ((long)buf[10 + 4 * i] << 8) | buf[11 + 4 * i];
                views++;
            }
            memmove(buf, buf + 8 + len, have - 8 - len);
            have -= 8 + len;
        }
    }
    close(player_fd);
    player_fd = -1;
    out = fopen(SYNCPLAY_FAKE_LIVE_OUT ".player", "w");
    if (out != NULL) {
        fprintf(out, "frames:%u first_idr_with_sps:%u views:%u last_view:%ld,%ld,%ld,%ld,%ld\n",
                frames, first_ok, views, view[0], view[1], view[2], view[3], view[4]);
        fclose(out);
    }
    return NULL;
}

static int player_connect(void)
{
    struct sockaddr_in address;
    int tries;

    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(SYNCPLAY_PLAYER_PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (tries = 0; tries < 50; tries++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);

        if (fd >= 0 && connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0)
            return fd;
        if (fd >= 0)
            close(fd);
        nanosleep(&(struct timespec){ 0, 100000000 }, NULL);
    }
    return -1;
}

static void *live_app(void *argument)
{
    FILE *out = fopen(SYNCPLAY_FAKE_LIVE_OUT ".app", "w");

    (void)argument;
    if (out == NULL)
        return NULL;
    /* Revision 38: the player connects first and gets the pictures since
     * the last IDR, then the live ones. */
    player_fd = player_connect();
    if (player_fd >= 0 && pthread_create(&live_threads[1], NULL, live_player, NULL) == 0)
        player_thread_started = 1;
    nanosleep(&(struct timespec){ 0, 500000000 }, NULL);
    live_request(out, "/start");
    live_request(out, "/view?on=1&x=57&y=68&w=686&h=412");
    live_request(out, "/touch?p=0,1,400,240");
    live_request(out, "/touch?p=0,0,400,240");
    live_request(out, "/touch?p=0,1,10,20;1,1,790,470");
    live_request(out, "/touch?p=bad");
    live_request(out, "/event?s=lecture&c=0&p=1234&f=2&e=mmr%20ok%3A%20test");
    live_request(out, "/live.ts");
    fclose(out);
    return NULL;
}

static void live_players_start(void)
{
    if (live_threads_started)
        return;
    live_threads_started = 1;
    if (pthread_create(&live_threads[0], NULL, live_app, NULL) != 0)
        fprintf(stderr, "fake: the app thread did not start\n");
}
#endif

static void screen_send_tcp(uint8_t flags, uint32_t sequence, const uint8_t *payload, size_t size,
                            int mss)
{
    tcp_send(SCREEN_PHONE_PORT, 7020, screen_tcp.accessory_next, flags, sequence, payload, size,
             mss);
}

/* Send what the window allows: at most 6000 bytes unacknowledged.
 * Revision 43: SYNCPLAY_FAKE_SCREEN_SWAP=1 holds the second data segment
 * back and sends it after the third (out of order, as after a lost USB
 * read and its resend); the accessory must keep the third. */
static void screen_pump(void)
{
    static int segments, held;
    static size_t held_at, held_size;
    const char *swap = getenv("SYNCPLAY_FAKE_SCREEN_SWAP");

    while (screen_tcp.sent < screen_tcp.size &&
           screen_tcp.sent - (size_t)(screen_tcp.highest_ack - (SCREEN_ISN + 1)) < 6000 &&
           ncm_tx_count < 80) {
        size_t n = screen_tcp.size - screen_tcp.sent;

        if (n > PHONE_SEGMENT)
            n = PHONE_SEGMENT;
        if (swap && *swap == '1' && segments == 1 && !held) {
            held = 1;
            held_at = screen_tcp.sent;
            held_size = n;
            screen_tcp.sent += n;
            segments++;
            continue;
        }
        screen_send_tcp(0x18, SCREEN_ISN + 1 + (uint32_t)screen_tcp.sent,
                        screen_tcp.data + screen_tcp.sent, n, 0);
        screen_tcp.sent += n;
        segments++;
        if (held == 1) {
            held = 2;
            screen_send_tcp(0x18, SCREEN_ISN + 1 + (uint32_t)held_at, screen_tcp.data + held_at,
                            held_size, 0);
        }
    }
    if (held == 1 && ncm_tx_count < 80) {
        held = 2; /* nothing came after it: send it now, in order */
        screen_send_tcp(0x18, SCREEN_ISN + 1 + (uint32_t)held_at, screen_tcp.data + held_at,
                        held_size, 0);
    }
}

/* The clip as an iPhone sends it: configuration, then sealed pictures
 * 1/30 s apart. */
static void screen_build(void)
{
    static struct h264_sample sample;
    uint8_t key[32];
    unsigned i;
    size_t n;

    if (h264_sample_load(SYNCPLAY_FAKE_H264, &sample) != 0) {
        fprintf(stderr, "fake: cannot load %s\n", SYNCPLAY_FAKE_H264);
        return;
    }
    controller_screen_key(&phone_controller, screen_connection_id, key);
    n = controller_screen_message(key, 0, 1, 0, sample.avcc, sample.avcc_size, screen_tcp.data,
                                  sizeof(screen_tcp.data));
    screen_tcp.size = n;
    for (i = 0; i < sample.units && n > 0; i++) {
        uint64_t ntp = ((uint64_t)5000 << 32) + (uint64_t)i * (((uint64_t)1 << 32) / 30);

        n = controller_screen_message(key, i, 0, ntp, sample.data + sample.unit_offset[i],
                                      sample.unit_size[i], screen_tcp.data + screen_tcp.size,
                                      sizeof(screen_tcp.data) - screen_tcp.size);
        screen_tcp.size += n;
    }
    screen_tcp.units = sample.units;
    screen_sample = &sample;
    if (n == 0)
        fprintf(stderr, "fake: the screen stream does not fit\n");
}

/* Revision 32: a key frame request is answered with the clip's last group
 * of pictures (from its last IDR), sealed with the next counters, 1/30 s
 * apart after the clip, once. */
static void screen_keyframe(void)
{
    uint8_t key[32];
    unsigned i, first = 0;
    size_t n = 1;

    if (!screen_tcp.established || screen_tcp.units == 0 || screen_sample == NULL ||
        screen_tcp.keyframes_answered++)
        return;
    for (i = 0; i < screen_sample->units; i++)
        if (screen_sample->unit_idr[i])
            first = i;
    controller_screen_key(&phone_controller, screen_connection_id, key);
    for (i = first; i < screen_sample->units && n > 0; i++) {
        unsigned index = screen_tcp.units++;
        uint64_t ntp = ((uint64_t)5000 << 32) + (uint64_t)index * (((uint64_t)1 << 32) / 30);

        n = controller_screen_message(key, index, 0, ntp,
                                      screen_sample->data + screen_sample->unit_offset[i],
                                      screen_sample->unit_size[i], screen_tcp.data + screen_tcp.size,
                                      sizeof(screen_tcp.data) - screen_tcp.size);
        screen_tcp.size += n;
    }
    if (n == 0)
        fprintf(stderr, "fake: the key frame answer does not fit\n");
    screen_pump();
}

static int screen_on_tcp(const uint8_t *frame, size_t size)
{
    const uint8_t *ip = frame + 14, *tcp = frame + 54;
    size_t length = (size_t)((ip[4] << 8) | ip[5]), header = (size_t)(tcp[12] >> 4) * 4;
    uint8_t flags = tcp[13];
    uint32_t sequence = get32(tcp + 4);

    if (length + 54 > size || length < 20 || header < 20 || header > length ||
        ((tcp[2] << 8) | tcp[3]) != SCREEN_PHONE_PORT ||
        tcp_sum(ip + 8, ip + 24, tcp, length) != 0xffff) {
        fprintf(stderr, "fake: malformed screen segment from the accessory\n");
        return 1;
    }
    if (flags & 0x04) {
        screen_tcp.reset_seen = 1;
        return 1;
    }
    if ((flags & 0x12) == 0x12) {
        if (get32(tcp + 8) != SCREEN_ISN + 1 || screen_tcp.established)
            return 1;
        screen_tcp.established = 1;
        screen_tcp.accessory_next = sequence + 1;
        screen_tcp.highest_ack = SCREEN_ISN + 1;
        screen_send_tcp(0x10, SCREEN_ISN + 1, NULL, 0, 0);
        screen_build();
        screen_pump();
        return 1;
    }
    if (!(flags & 0x10) || !screen_tcp.established) {
        fprintf(stderr, "fake: screen segment without ACK\n");
        return 1;
    }
    if (length > header)
        fprintf(stderr, "fake: the accessory sent data on the screen connection\n");
    if (get32(tcp + 8) - screen_tcp.highest_ack < 0x80000000u)
        screen_tcp.highest_ack = get32(tcp + 8);
#ifdef SYNCPLAY_FAKE_LIVE_OUT
    if (screen_tcp.size > 0 &&
        (size_t)(screen_tcp.highest_ack - (SCREEN_ISN + 1)) >= screen_tcp.size)
        live_players_start();
#endif
    screen_pump();
    return 1;
}

static void phone_check_stream_setup(const uint8_t *body, size_t size)
{
    struct syncplay_bplist_reader r;
    struct syncplay_bplist_value root, v, d;
    uint64_t index;
    int ok = syncplay_bplist_open(&r, body, size) == 0 &&
             syncplay_bplist_get(&r, r.top, &root) == 0 && root.count == 1 &&
             syncplay_bplist_lookup(&r, &root, "streams", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.type == 'a' && v.count == 1 &&
             syncplay_bplist_child(&r, &v, 0, &index) == 0 &&
             syncplay_bplist_get(&r, index, &d) == 0 &&
             syncplay_bplist_lookup(&r, &d, "type", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.integer == 110 &&
             syncplay_bplist_lookup(&r, &d, "dataPort", &index) == 0 &&
             syncplay_bplist_get(&r, index, &v) == 0 && v.integer == 7020;

    if (!ok)
        fprintf(stderr, "fake: the stream SETUP answer is not the expected one\n");
    screen_tcp.syn_sent = 1;
    screen_send_tcp(0x02, SCREEN_ISN, NULL, 0, 1);
}

/* Act on one response body; advance the script. */
static void phone_on_response(const uint8_t *body, size_t size)
{
    uint8_t out[1200];
    size_t n;

    switch (phone_tcp.step++) {
    case 0: /* M2 */
        n = controller_setup_m3(&phone_controller, body, size, out, sizeof(out));
        if (n == 0) {
            fprintf(stderr, "fake: unusable pair-setup M2\n");
            return;
        }
        phone_request("POST", "/pair-setup", out, n);
        break;
    case 1: /* M4 */
        if (strcmp(scenario(), "apbadcode") == 0) {
            if (controller_error(body, size) != 2)
                fprintf(stderr, "fake: a wrong setup code was not refused\n");
            phone_tcp.done = 1;
            return;
        }
        n = controller_setup_m5(&phone_controller, body, size, out, sizeof(out));
        if (n == 0) {
            fprintf(stderr, "fake: pair-setup M4 proof does not match\n");
            return;
        }
        phone_request("POST", "/pair-setup", out, n);
        break;
    case 2: /* M6 */
        if (controller_setup_m6(&phone_controller, body, size) != 0) {
            fprintf(stderr, "fake: pair-setup M6 does not verify\n");
            return;
        }
        if (!start_session_key_valid ||
            memcmp(phone_controller.accessory_ltpk, start_session_key, 32) != 0)
            fprintf(stderr, "fake: the M6 key is not the CarPlayStartSession key\n");
        n = controller_verify_m1(&phone_controller, out, sizeof(out));
        phone_request("POST", "/pair-verify", out, n);
        break;
    case 3: /* verify M2 */
        n = controller_verify_m3(&phone_controller, body, size, out, sizeof(out));
        if (n == 0) {
            fprintf(stderr, "fake: pair-verify M2 does not verify\n");
            return;
        }
        phone_request("POST", "/pair-verify", out, n);
        break;
    case 4: /* verify M4 */
        if (controller_verify_m4(&phone_controller, body, size) != 0) {
            fprintf(stderr, "fake: pair-verify M4 refused\n");
            return;
        }
        phone_tcp.encrypted = 1;
        n = controller_auth_setup_m1(&phone_controller, out);
        if (strcmp(scenario(), "apauthbad") == 0)
            out[0] = 2;
        phone_request("POST", "/auth-setup", out, n);
        break;
    case 5: /* auth-setup */
        phone_check_auth_setup(body, size);
        n = phone_plist(out, sizeof(out), 2);
        phone_request("SETUP", "rtsp://fe80::2/1234567890", out, n);
        break;
    case 6: /* session SETUP */
        phone_check_session_setup(body, size);
        phone_start_session();
        n = phone_plist(out, sizeof(out), 0);
        phone_request("GET", "/info", out, n);
        break;
    case 7: /* info */
        phone_check_info(body, size);
        if (strcmp(scenario(), "apnostreams") == 0) {
            phone_request("POST", "/feedback", NULL, 0);
            break;
        }
        n = phone_plist(out, sizeof(out), 1);
        phone_request("SETUP", "rtsp://fe80::2/1234567890", out, n);
        break;
    case 8: /* the stream SETUP, or /feedback in apnostreams */
        if (strcmp(scenario(), "apnostreams") == 0) {
            if (size != 0)
                fprintf(stderr, "fake: /feedback answered with a body\n");
        } else {
            phone_check_stream_setup(body, size);
        }
        phone_tcp.done = 1;
        break;
    default:
        fprintf(stderr, "fake: unexpected response from the accessory\n");
        break;
    }
}

/* Parse whole responses out of rx. */
static void phone_process(void)
{
    for (;;) {
        char head[600], expect[40];
        size_t i, end = 0, length;
        const char *p;

        for (i = 0; i + 3 < phone_tcp.rx_size; i++) {
            if (memcmp(phone_tcp.rx + i, "\r\n\r\n", 4) == 0) {
                end = i + 4;
                break;
            }
        }
        if (end == 0 || end >= sizeof(head))
            return;
        memcpy(head, phone_tcp.rx, end);
        head[end] = '\0';
        p = strstr(head, "Content-Length: ");
        length = p != NULL ? (size_t)strtoul(p + 16, NULL, 10) : 0;
        if (phone_tcp.rx_size < end + length)
            return;
        snprintf(expect, sizeof(expect), "\r\nCSeq: %u\r\n", phone_tcp.cseq);
        if (phone_tcp.step == 5 && strcmp(scenario(), "apauthbad") == 0) {
            if (strncmp(head, "RTSP/1.0 400 Bad Request\r\n", 26) != 0 ||
                strstr(head, expect) == NULL || length != 0)
                fprintf(stderr, "fake: a malformed auth-setup was not refused\n");
            phone_tcp.step++;
            phone_tcp.done = 1;
        } else if (phone_tcp.step == 8 && strcmp(scenario(), "apnostreams") == 0) {
            if (strncmp(head, "RTSP/1.0 200 OK\r\n", 17) != 0 || strstr(head, expect) == NULL ||
                strstr(head, "\r\nContent-Length: 0\r\n") == NULL)
                fprintf(stderr, "fake: unexpected /feedback answer\n");
            else
                phone_on_response(phone_tcp.rx + end, length);
        } else if (strncmp(head, "RTSP/1.0 200 OK\r\n", 17) != 0 || strstr(head, expect) == NULL ||
            strstr(head, phone_tcp.step == 5   ? "\r\nContent-Type: application/octet-stream\r\n"
                         : phone_tcp.step >= 6 ? "\r\nContent-Type: application/x-apple-binary-plist\r\n"
                                               : "\r\nContent-Type: application/pairing+tlv8\r\n") == NULL)
            fprintf(stderr, "fake: unexpected RTSP response head\n");
        else
            phone_on_response(phone_tcp.rx + end, length);
        memmove(phone_tcp.rx, phone_tcp.rx + end + length, phone_tcp.rx_size - end - length);
        phone_tcp.rx_size -= end + length;
    }
}

static void phone_receive(const uint8_t *data, size_t size)
{
    if (!phone_tcp.encrypted) {
        if (size > sizeof(phone_tcp.rx) - phone_tcp.rx_size)
            return;
        memcpy(phone_tcp.rx + phone_tcp.rx_size, data, size);
        phone_tcp.rx_size += size;
    } else {
        size_t plain = 0;
        long used;

        if (size > sizeof(phone_tcp.crx) - phone_tcp.crx_size)
            return;
        memcpy(phone_tcp.crx + phone_tcp.crx_size, data, size);
        phone_tcp.crx_size += size;
        used = controller_decrypt(&phone_controller, phone_tcp.crx, phone_tcp.crx_size,
                                  phone_tcp.rx + phone_tcp.rx_size,
                                  sizeof(phone_tcp.rx) - phone_tcp.rx_size, &plain);
        if (used < 0) {
            fprintf(stderr, "fake: the accessory's control frame does not decrypt\n");
            return;
        }
        memmove(phone_tcp.crx, phone_tcp.crx + used, phone_tcp.crx_size - (size_t)used);
        phone_tcp.crx_size -= (size_t)used;
        phone_tcp.rx_size += plain;
    }
    phone_process();
}

/* Start the AirPlay conversation once the handshake completed. */
static void phone_start(void)
{
    uint8_t m1[64];
    size_t n;

    controller_init(&phone_controller, 0x31,
                    strcmp(scenario(), "apbadcode") == 0 ? "0000" : "3939");
    if (strcmp(scenario(), "apnodata") == 0)
        return;
    if (strcmp(scenario(), "apverify") == 0) {
        /* Paired by an earlier run: the accessory's key is the 0x4301 one. */
        if (!start_session_key_valid) {
            fprintf(stderr, "fake: no CarPlayStartSession key to verify against\n");
            return;
        }
        memcpy(phone_controller.accessory_ltpk, start_session_key, 32);
        phone_controller.accessory_known = 1;
        phone_tcp.step = 3;
        n = controller_verify_m1(&phone_controller, m1, sizeof(m1));
        phone_request("POST", "/pair-verify", m1, n);
        return;
    }
    n = controller_setup_m1(&phone_controller, m1, sizeof(m1));
    phone_request("POST", "/pair-setup", m1, n);
    /* The same request again with the same sequence: a retransmission. */
    {
        uint32_t next = phone_tcp.phone_next;
        uint8_t again[600];
        int head = snprintf((char *)again, sizeof(again),
                            "POST /pair-setup RTSP/1.0\r\nX-Apple-AbsoluteTime: 786000000\r\n"
                            "X-Apple-HKP: 3\r\nX-Apple-Client-Name: Fake iPhone\r\n"
                            "X-Apple-Client-ID: 0123456789ABCDEF\r\nContent-Length: %lu\r\n"
                            "Content-Type: application/x-apple-binary-plist\r\nCSeq: 1\r\n"
                            "User-Agent: AirPlay/950.7.1\r\n\r\n",
                            (unsigned long)n);

        memcpy(again + head, m1, n);
        phone_tcp.phone_next = PHONE_ISN + 1;
        phone_send_bytes(again, (size_t)head + n);
        phone_tcp.phone_next = next;
    }
}

/* Returns 1 when frame is TCP from the accessory's port 7000 (checked
 * fully, checksum included), else 0. */
static int phone_on_tcp(const uint8_t *frame, size_t size)
{
    const uint8_t *ip = frame + 14, *tcp = frame + 54;
    size_t length, header;
    uint8_t flags;
    uint32_t sequence;

    if (size < 74 || frame[12] != 0x86 || frame[13] != 0xdd || ip[6] != 6)
        return 0;
    length = (size_t)((ip[4] << 8) | ip[5]);
    header = (size_t)(tcp[12] >> 4) * 4;
    if (tcp[0] == 0x1b && tcp[1] == 0x62 && memcmp(frame, phone_mac, 6) == 0 &&
        memcmp(frame + 6, expected_host_mac(), 6) == 0 && ip[7] == 64 &&
        memcmp(ip + 8, head_unit_ip, 16) == 0 && memcmp(ip + 24, phone_ip, 16) == 0)
        return event_on_tcp(frame, size); /* from 7010 */
    if (tcp[0] == 0x1b && tcp[1] == 0x6c && memcmp(frame, phone_mac, 6) == 0 &&
        memcmp(frame + 6, expected_host_mac(), 6) == 0 && ip[7] == 64 &&
        memcmp(ip + 8, head_unit_ip, 16) == 0 && memcmp(ip + 24, phone_ip, 16) == 0)
        return screen_on_tcp(frame, size); /* from 7020 */
    if (memcmp(frame, phone_mac, 6) != 0 || memcmp(frame + 6, expected_host_mac(), 6) != 0 ||
        ip[7] != 64 || memcmp(ip + 8, head_unit_ip, 16) != 0 || memcmp(ip + 24, phone_ip, 16) != 0 ||
        length + 54 > size || length < 20 || header < 20 || header > length ||
        tcp[0] != 0x1b || tcp[1] != 0x58 || ((tcp[2] << 8) | tcp[3]) != PHONE_PORT ||
        tcp_sum(ip + 8, ip + 24, tcp, length) != 0xffff) {
        fprintf(stderr, "fake: malformed TCP segment from the accessory\n");
        return 1;
    }
    flags = tcp[13];
    sequence = get32(tcp + 4);
    if (flags & 0x04) {
        if (sequence != phone_tcp.accessory_next && phone_tcp.syn_ack_valid)
            fprintf(stderr, "fake: reset with an unexpected sequence number\n");
        phone_tcp.reset_seen = 1;
        return 1;
    }
    if ((flags & 0x12) == 0x12) {
        if (get32(tcp + 8) != PHONE_ISN + 1 || header != 24 || tcp[20] != 2 || tcp[21] != 4 ||
            tcp[22] != 0x05 || tcp[23] != 0xa0 || length != header) {
            fprintf(stderr, "fake: unexpected SYN-ACK\n");
            return 1;
        }
        phone_tcp.syn_acks++;
        if (phone_tcp.syn_ack_valid)
            return 1;
        phone_tcp.syn_ack_valid = 1;
        phone_tcp.accessory_next = sequence + 1;
        phone_tcp.phone_next = PHONE_ISN + 1;
        phone_tcp.highest_ack = PHONE_ISN + 1;
        phone_send_tcp(0x10, phone_tcp.phone_next, NULL, 0, 0);
        phone_start();
        return 1;
    }
    if (!(flags & 0x10) || !phone_tcp.syn_ack_valid) {
        fprintf(stderr, "fake: TCP segment without ACK from the accessory\n");
        return 1;
    }
    if (get32(tcp + 8) - phone_tcp.highest_ack < 0x80000000u)
        phone_tcp.highest_ack = get32(tcp + 8);
    if (length > header) {
        if (sequence == phone_tcp.accessory_next) {
            phone_tcp.accessory_next += (uint32_t)(length - header);
            phone_send_tcp(0x10, phone_tcp.phone_next, NULL, 0, 0);
            phone_receive(tcp + header, length - header);
        } else {
            /* A resend of data already taken: acknowledge again. */
            phone_send_tcp(0x10, phone_tcp.phone_next, NULL, 0, 0);
        }
    }
    return 1;
}

/* When the probe exits, the conversation must have gone as scripted. */
static void phone_tcp_check(void)
{
    if (!phone_tcp.syn_sent)
        return;
    if (!phone_tcp.syn_ack_valid)
        fprintf(stderr, "fake: no SYN-ACK for the SYN\n");
    else if (strcmp(scenario(), "apnodata") != 0 && !phone_tcp.done)
        fprintf(stderr, "fake: the AirPlay exchange stopped at step %d\n", phone_tcp.step);
    else if (phone_tcp.highest_ack != phone_tcp.phone_next)
        fprintf(stderr, "fake: acknowledged up to %lu of %lu\n",
                (unsigned long)phone_tcp.highest_ack, (unsigned long)phone_tcp.phone_next);
    else if (!phone_tcp.reset_seen)
        fprintf(stderr, "fake: no reset when the probe ended\n");
    else if (event_tcp.syn_sent && (!event_tcp.answered || !event_tcp.reset_seen ||
                                    event_tcp.highest_ack != event_tcp.phone_next))
        fprintf(stderr, "fake: the event connection did not complete (answered %d reset %d)\n",
                event_tcp.answered, event_tcp.reset_seen);
    else if (screen_tcp.syn_sent &&
             (!screen_tcp.established || screen_tcp.size == 0 || !screen_tcp.reset_seen ||
              screen_tcp.highest_ack != SCREEN_ISN + 1 + (uint32_t)screen_tcp.size))
        fprintf(stderr, "fake: the screen stream did not complete (acked %lu of %lu, reset %d)\n",
                (unsigned long)(screen_tcp.highest_ack - (SCREEN_ISN + 1)),
                (unsigned long)screen_tcp.size, screen_tcp.reset_seen);
    else if (event_tcp.syn_sent && (!phone_timing.answer_ok || phone_timing.probe_requests == 0))
        fprintf(stderr, "fake: the timing exchange did not complete (answer %d requests %d)\n",
                phone_timing.answer_ok, phone_timing.probe_requests);
}

static void ncm_on_accessory_frame(void *context, const uint8_t *frame, size_t size)
{
    (void)context;
    if (phone_on_tcp(frame, size) || phone_on_udp(frame, size))
        return;
    if (!advertisement_valid(frame, size))
        return;
    advertisements_valid++;
    if (advertisements_valid != 1 || strcmp(scenario(), "ncmnoconnect") == 0)
        return;
    phone_tcp.syn_sent = 1;
    atexit(phone_tcp_check);
    phone_send_tcp(0x02, PHONE_ISN, NULL, 0, 1);
}

static void device_ncm_receive(const uint8_t *bytes, size_t size)
{
    if (syncplay_ntb16_parse(bytes, size, ncm_on_accessory_frame, NULL) < 0)
        fprintf(stderr, "fake: malformed NTB16 from the accessory\n");
}

/* Revision 21, after DiPlay's NcmUsbBridge: the iPhone NAKs NCM OUT until a
 * valid CarPlayStartSession, and its traffic starts once a frame from the
 * head unit has been accepted (the link opened). Scenarios: ncmnak (OUT
 * always NAKed) and ncmlate (traffic only after a CarPlayStartSession that
 * arrives once the link is open, so the accessory has to start again). */
static int ncm_traffic_started;

static void ncm_maybe_start_traffic(void)
{
    if (ncm_traffic_started || !ncm_alternate_selected || !ncm_link_open)
        return;
    ncm_traffic_started = 1;
    ncm_start_traffic();
}

/* Returns 1 when the iPhone takes an NCM OUT transfer. */
static int ncm_accepts_out(void)
{
    if (!start_session_valid || strcmp(scenario(), "ncmnak") == 0)
        return 0;
    if (!ncm_link_open) {
        ncm_link_open = 1;
        if (strcmp(scenario(), "ncmlate") != 0)
            ncm_maybe_start_traffic();
    }
    return 1;
}

/* CarPlayStartSession: check the wired endpoint, then start the network. */
static void device_start_session(const struct syncplay_iap2_message *message)
{
    struct syncplay_iap2_parameter wired, address, port, identifier, key, version;
    const uint8_t *mac = expected_host_mac();
    char expected[18];
    size_t offset = 0;

    /* Revision 23: the device identifier must be the MAC the fake's own
     * descriptor announced (lowercase, colon-separated, with its NUL). */
    snprintf(expected, sizeof(expected), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2],
             mac[3], mac[4], mac[5]);
    if (syncplay_iap2_parameter_find(message, 3, &identifier) != 1 || identifier.size != 18 ||
        memcmp(identifier.data, expected, 18) != 0) {
        fprintf(stderr, "fake: CarPlayStartSession with an unexpected device identifier\n");
        return;
    }
    if (syncplay_iap2_parameter_find(message, 0, &wired) != 1 ||
        syncplay_iap2_parameter_next(wired.data, wired.size, &offset, &address) != 1 ||
        address.id != 0 || address.size != 8 || memcmp(address.data, "fe80::2", 8) != 0 ||
        syncplay_iap2_parameter_find(message, 2, &port) != 1 || port.size != 4 ||
        memcmp(port.data, "\x00\x00\x1b\x58", 4) != 0 ||
        syncplay_iap2_parameter_find(message, 3, &identifier) != 1 ||
        syncplay_iap2_parameter_find(message, 4, &key) != 1 || key.size != 65 ||
        syncplay_iap2_parameter_find(message, 5, &version) != 1)
        return;
    /* Revision 25: the accessory's Ed25519 key, lowercase hex. */
    {
        size_t i;
        unsigned v;
        char pair[3] = { 0, 0, 0 };

        start_session_key_valid = key.data[64] == 0;
        for (i = 0; i < 32 && start_session_key_valid; i++) {
            pair[0] = (char)key.data[2 * i];
            pair[1] = (char)key.data[2 * i + 1];
            if (!((pair[0] >= '0' && pair[0] <= '9') || (pair[0] >= 'a' && pair[0] <= 'f')) ||
                !((pair[1] >= '0' && pair[1] <= '9') || (pair[1] >= 'a' && pair[1] <= 'f')) ||
                sscanf(pair, "%2x", &v) != 1)
                start_session_key_valid = 0;
            else
                start_session_key[i] = (uint8_t)v;
        }
        if (!start_session_key_valid)
            fprintf(stderr, "fake: CarPlayStartSession public key is not lowercase hex\n");
    }
    start_session_valid++;
    if (strcmp(scenario(), "ncmlate") != 0 || ncm_link_open)
        ncm_maybe_start_traffic();
}

/* MFi authentication (revision 18): the fake takes the public key from the
 * certificate in 0xAA01, sends a random 32-byte challenge (0xAA02) and
 * verifies the raw r||s signature in 0xAA03, then answers 0xAA05, or 0xAA04
 * in scenario authfail. Scenario authsilent never sends the challenge. */
static EVP_PKEY *mfi_peer_key;
static uint8_t mfi_challenge[32];

static void device_mfi_certificate(struct fake_conn *conn, const struct syncplay_iap2_frame *frame,
                                   const struct syncplay_iap2_message *message)
{
    struct syncplay_iap2_parameter certificate;
    uint8_t request[6 + 4 + 32];
    const unsigned char *cursor;
    PKCS7 *container;
    size_t size;

    if (syncplay_iap2_parameter_find(message, 0, &certificate) != 1)
        return;
    cursor = certificate.data;
    container = d2i_PKCS7(NULL, &cursor, (long)certificate.size);
    if (certificate.size <= sizeof(mfi_certificate)) {
        memcpy(mfi_certificate, certificate.data, certificate.size);
        mfi_certificate_size = certificate.size;
    }
    if (container != NULL && PKCS7_type_is_signed(container) &&
        sk_X509_num(container->d.sign->cert) > 0) {
        EVP_PKEY_free(mfi_peer_key);
        mfi_peer_key = X509_get_pubkey(sk_X509_value(container->d.sign->cert, 0));
    }
    PKCS7_free(container);
    if (mfi_peer_key == NULL || strcmp(scenario(), "authsilent") == 0)
        return;
    (void)RAND_bytes(mfi_challenge, sizeof(mfi_challenge));
    size = syncplay_iap2_single_parameter(0xaa02, 0, mfi_challenge, sizeof(mfi_challenge), request,
                                          sizeof(request));
    device_iap2_reply(conn, frame->sequence, request, size);
}

static void device_mfi_response(struct fake_conn *conn, const struct syncplay_iap2_frame *frame,
                                const struct syncplay_iap2_message *message)
{
    static const uint8_t succeeded[] = { 0x40, 0x40, 0x00, 0x06, 0xaa, 0x05 };
    static const uint8_t failed[] = { 0x40, 0x40, 0x00, 0x06, 0xaa, 0x04 };
    struct syncplay_iap2_parameter response;
    ECDSA_SIG *signature = ECDSA_SIG_new();
    BIGNUM *r = NULL, *s = NULL;
    unsigned char der[80], *cursor = der;
    EVP_PKEY_CTX *context = NULL;
    int verified = 0, der_size;

    if (syncplay_iap2_parameter_find(message, 0, &response) == 1 && response.size == 64 &&
        mfi_peer_key != NULL && signature != NULL &&
        (r = BN_bin2bn(response.data, 32, NULL)) != NULL &&
        (s = BN_bin2bn(response.data + 32, 32, NULL)) != NULL && ECDSA_SIG_set0(signature, r, s) == 1) {
        r = s = NULL;
        der_size = i2d_ECDSA_SIG(signature, &cursor);
        context = EVP_PKEY_CTX_new(mfi_peer_key, NULL);
        verified = der_size > 0 && context != NULL && EVP_PKEY_verify_init(context) == 1 &&
                   EVP_PKEY_verify(context, der, (size_t)der_size, mfi_challenge,
                                   sizeof(mfi_challenge)) == 1;
    }
    EVP_PKEY_CTX_free(context);
    BN_free(r);
    BN_free(s);
    ECDSA_SIG_free(signature);
    if (verified && strcmp(scenario(), "authfail") != 0) {
        /* As on the APIM (r18): CarPlayAvailability right after success,
         * here with wired available and an 11-byte USB identifier. */
        static const uint8_t availability[] = {
            0x40, 0x40, 0x00, 0x1e, 0x43, 0x00, 0x00, 0x18, 0x00, 0x00,
            0x00, 0x05, 0x00, 0x00, 0x01,
            0x00, 0x0f, 0x00, 0x01, 'F', 'A', 'K', 'E', '-', 'U', 'S', 'B', '-', 'I', 0x00
        };

        device_iap2_reply(conn, frame->sequence, succeeded, sizeof(succeeded));
        if (strcmp(scenario(), "noavail") != 0)
            device_iap2_reply(conn, frame->sequence, availability, sizeof(availability));
    } else {
        device_iap2_reply(conn, frame->sequence, failed, sizeof(failed));
    }
}

/* Revision 19: answer the accessory's power update and subscriptions as an
 * iPhone would, with a PowerUpdate and a NowPlayingUpdate whose title must
 * never reach the report. */
static unsigned power_source_updates;
static unsigned subscriptions_seen;

static void device_iap2_bring_up(struct fake_conn *conn, const struct syncplay_iap2_frame *frame,
                                 const struct syncplay_iap2_message *message)
{
    static const uint8_t power_update[] = { 0x40, 0x40, 0x00, 0x0b, 0xae, 0x01,
                                            0x00, 0x05, 0x00, 0x00, 0x01 };
    static const uint8_t now_playing[] = {
        0x40, 0x40, 0x00, 0x20, 0x50, 0x01, 0x00, 0x1a, 0x00, 0x00,
        0x00, 0x16, 0x00, 0x01, 'S', 'e', 'c', 'r', 'e', 't', ' ', 'S', 'o', 'n', 'g', ' ',
        'T', 'i', 't', 'l', 'e', 0x00
    };
    struct syncplay_iap2_parameter current, charging;

    switch (message->id) {
    case 0xae03:
        if (syncplay_iap2_parameter_find(message, 0, &current) == 1 && current.size == 2 &&
            current.data[0] == 0x03 && current.data[1] == 0xe8 &&
            syncplay_iap2_parameter_find(message, 1, &charging) == 1 && charging.size == 1 &&
            charging.data[0] == 1)
            power_source_updates++;
        break;
    case 0xae00:
        /* Answered only after a correct PowerSourceUpdate (1,000 mA,
         * charging), so the fixture sees 0xAE01 only when it was right. */
        subscriptions_seen++;
        if (power_source_updates > 0)
            device_iap2_reply(conn, frame->sequence, power_update, sizeof(power_update));
        break;
    case 0x5000:
        subscriptions_seen++;
        device_iap2_reply(conn, frame->sequence, now_playing, sizeof(now_playing));
        break;
    case 0x5200:
    case 0x4157:
    case 0x4154:
        subscriptions_seen++;
        break;
    default:
        break;
    }
}

static void device_iap2_control(struct fake_conn *conn, const struct syncplay_iap2_frame *frame)
{
    static const uint8_t accepted[] = { 0x40, 0x40, 0x00, 0x06, 0x1d, 0x02 };
    static const uint8_t certificate_request[] = { 0x40, 0x40, 0x00, 0x06, 0xaa, 0x00 };
    static const uint8_t carplay_rejected[] = { 0x40, 0x40, 0x00, 0x12, 0x1d, 0x03,
                                                0x00, 0x06, 0x00, 0x06, 0x43, 0x01,
                                                0x00, 0x06, 0x00, 0x07, 0x43, 0x00 };
    static const uint8_t name_rejected[] = { 0x40, 0x40, 0x00, 0x0a, 0x1d, 0x03,
                                             0x00, 0x04, 0x00, 0x00 };
    struct syncplay_iap2_message message;
    int retry = strcmp(scenario(), "identretry") == 0;

    if (syncplay_iap2_message_parse(frame->payload, frame->payload_size, &message) != 0)
        return;
    if (message.id == 0xaa01) {
        device_mfi_certificate(conn, frame, &message);
        return;
    }
    if (message.id == 0xaa03) {
        device_mfi_response(conn, frame, &message);
        return;
    }
    if (message.id == 0x4301) {
        device_start_session(&message);
        return;
    }
    if (message.id == 0xae03 || message.id == 0xae00 || message.id == 0x5000 ||
        message.id == 0x5200 || message.id == 0x4157 || message.id == 0x4154) {
        device_iap2_bring_up(conn, frame, &message);
        return;
    }
    if (message.id != SYNCPLAY_IAP2_IDENTIFICATION_INFORMATION)
        return;
    identification_count++;
    if (strcmp(scenario(), "identsilent") == 0)
        return;
    if (strcmp(scenario(), "identrefuse") == 0) {
        device_iap2_reply(conn, frame->sequence, name_rejected, sizeof(name_rejected));
        return;
    }
    if (retry && identification_count == 1) {
        if (identification_valid(&message, 1))
            device_iap2_reply(conn, frame->sequence, carplay_rejected, sizeof(carplay_rejected));
        return;
    }
    /* The retry must leave the rejected CarPlay pair out. */
    if (!identification_valid(&message, retry ? 0 : 1))
        return;
    device_iap2_reply(conn, frame->sequence, accepted, sizeof(accepted));
    device_iap2_reply(conn, frame->sequence, certificate_request, sizeof(certificate_request));
}

static void device_answer_iap2(struct fake_conn *conn)
{
    static const uint8_t detect[6] = { 0xff, 0x55, 0x02, 0x00, 0xee, 0x10 };
    static const struct syncplay_iap2_link_params iphone = {
        1, 5, 65535, 0, 0, 0, 0, 3,
        { { 10, SYNCPLAY_IAP2_SESSION_CONTROL, 2 },
          { 11, SYNCPLAY_IAP2_SESSION_EXTERNAL_ACCESSORY, 1 },
          { 12, SYNCPLAY_IAP2_SESSION_FILE_TRANSFER, 2 } }
    };
    /* As on the APIM (r16): the iPhone opens with StartIdentification. */
    static const uint8_t start_identification[] = { 0x40, 0x40, 0x00, 0x06, 0x1d, 0x00 };

    for (;;) {
        struct syncplay_iap2_frame frame;
        size_t consumed = 0;
        enum syncplay_iap2_frame_status status;

        if (conn->request_size >= sizeof(detect) &&
            memcmp(conn->request, detect, sizeof(detect)) == 0) {
            memmove(conn->request, conn->request + sizeof(detect),
                    conn->request_size - sizeof(detect));
            conn->request_size -= sizeof(detect);
            device_tls_send(conn, detect, sizeof(detect));
            continue;
        }
        if (conn->request_size == 0)
            return;
        status = syncplay_iap2_decode_frame(conn->request, conn->request_size,
                                            sizeof(conn->request), &frame, &consumed);
        if (status == SYNCPLAY_IAP2_FRAME_INCOMPLETE)
            return;
        if (status == SYNCPLAY_IAP2_FRAME_INVALID) {
            consumed = 1;
        } else if ((frame.control & 0x80) && strcmp(scenario(), "iap2silent") != 0) {
            uint8_t sync[32];
            size_t sync_size = syncplay_iap2_link_params_encode(&iphone, sync, sizeof(sync));
            struct syncplay_iap2_link_params accessory;

            /* The accessory must offer the wired zero-acknowledgement link. */
            if (syncplay_iap2_link_params_decode(frame.payload, frame.payload_size, &accessory) == 0 &&
                accessory.max_retransmissions == 0 && accessory.max_cumulative_acks == 0 &&
                accessory.sessions[0].id == 10 && accessory.sessions[0].version == 2) {
                device_iap2_frame(conn, 0xc0, 33, frame.sequence, 0, sync, sync_size);
                iap2_peer_synced = 1;
            }
        } else if (frame.control == 0x40 && frame.payload_size == 0 && iap2_peer_synced &&
                   !iap2_peer_sent) {
            iap2_peer_sequence = 34;
            device_iap2_frame(conn, 0x40, iap2_peer_sequence, frame.sequence, 10,
                              start_identification, sizeof(start_identification));
            iap2_peer_sent = 1;
        } else if (frame.control == 0x40 && frame.payload_size > 0 && frame.session == 10 &&
                   iap2_peer_sent) {
            device_iap2_control(conn, &frame);
        }
        memmove(conn->request, conn->request + consumed, conn->request_size - consumed);
        conn->request_size -= consumed;
    }
}

/* Ciphertext from the host: advance the handshake, then decrypt requests. */
static void device_receive_tls(struct fake_conn *conn, const uint8_t *data, size_t size)
{
    int read;

    BIO_write(SSL_get_rbio(conn->ssl), data, (int)size);
    if (!conn->handshake_done) {
        int result = SSL_do_handshake(conn->ssl);

        device_flush_tls(conn);
        if (result != 1) {
            int error = SSL_get_error(conn->ssl, result);

            if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
                ERR_clear_error();
                end_tls(conn);
            }
            return;
        }
        conn->handshake_done = 1;
    }
    while ((read = SSL_read(conn->ssl, conn->request + conn->request_size,
                            (int)(sizeof(conn->request) - conn->request_size))) > 0)
        conn->request_size += (size_t)read;
    device_flush_tls(conn);
    if (conn == &lockdown_fc)
        device_answer_lockdown(conn);
    else
        device_answer_iap2(conn);
}

static void device_segment(struct fake_conn *conn, const struct syncplay_tcp_segment *segment)
{
    if (segment->flags & SYNCPLAY_TCP_SYN) {
        /* A new connection replaces the previous one on this port. */
        end_tls(conn);
        conn->peer_port = segment->source_port;
        conn->request_size = 0;
        conn->acknowledgement = segment->sequence + 1;
        conn->sequence = 5000;
        if (strcmp(scenario(), "muxrefuse") == 0 || (conn == &carkit_fc && !carkit_started)) {
            device_send_tcp(conn, SYNCPLAY_TCP_RST | SYNCPLAY_TCP_ACK, NULL, 0);
            conn->open = 0;
            return;
        }
        device_send_tcp(conn, SYNCPLAY_TCP_SYN | SYNCPLAY_TCP_ACK, NULL, 0);
        conn->sequence += 1;
        conn->open = 1;
        if (conn == &carkit_fc && strcmp(scenario(), "carkitplain") != 0)
            start_tls(conn);
        return;
    }
    if (!conn->open || segment->source_port != conn->peer_port)
        return;
    if (segment->flags & SYNCPLAY_TCP_RST) {
        /* Closed connection. */
        conn->open = 0;
        end_tls(conn);
        return;
    }
    if (segment->data_size == 0)
        return;
    conn->acknowledgement += (uint32_t)segment->data_size;
    if (conn->ssl != NULL) {
        device_receive_tls(conn, segment->data, segment->data_size);
    } else if ((conn == &lockdown_fc || conn == &check_fc) &&
               segment->data_size <= sizeof(conn->request) - conn->request_size) {
        memcpy(conn->request + conn->request_size, segment->data, segment->data_size);
        conn->request_size += segment->data_size;
        device_answer_lockdown(conn);
    }
}

static void device_receive(const uint8_t *bytes, size_t size)
{
    struct syncplay_usbmux_frame frame;
    size_t consumed;

    if (size > sizeof(device_rx) - device_rx_size)
        return;
    memcpy(device_rx + device_rx_size, bytes, size);
    device_rx_size += size;
    while (syncplay_usbmux_decode_frame(device_rx, device_rx_size, sizeof(device_rx),
                                        &frame, &consumed) == 1) {
        struct syncplay_tcp_segment segment;

        if (frame.protocol == SYNCPLAY_USBMUX_PROTOCOL_VERSION) {
            static const uint8_t reply[20] = { 0, 0, 0, 0, 0, 0, 0, 20, 0, 0, 0, 2 };

            if (strcmp(scenario(), "muxsilent") != 0)
                device_queue(reply, sizeof(reply));
        } else if (frame.protocol == SYNCPLAY_USBMUX_PROTOCOL_TCP &&
                   syncplay_tcp_decode(frame.payload, frame.payload_size, &segment) == 0) {
            if (segment.destination_port == SYNCPLAY_USBMUX_LOCKDOWN_PORT && lockdown_fc.open &&
                segment.source_port != lockdown_fc.peer_port)
                device_segment(&check_fc, &segment);
            else if (segment.destination_port == SYNCPLAY_USBMUX_LOCKDOWN_PORT)
                device_segment(&lockdown_fc, &segment);
            else if (segment.destination_port == CARKIT_PORT)
                device_segment(&carkit_fc, &segment);
        }
        memmove(device_rx, device_rx + consumed, device_rx_size - consumed);
        device_rx_size -= consumed;
    }
}
static usbd_device_instance_t instance_object;
static int busy_returned;
static int config6_attached;
/* As on the APIM, Ford's stack keeps configuration 2 active after the
 * CarPlay request until something selects another one. */
static int active_config = 2;

static usbd_device_descriptor_t device_descriptor;
static usbd_configuration_descriptor_t configuration_descriptor;
static usbd_interface_descriptor_t interface_descriptor;
static usbd_descriptors_t descriptor_union;

static const char *scenario(void)
{
    const char *value = getenv("SYNCPLAY_FAKE_USB");
    return value != NULL ? value : "accept";
}

static void pause_ms(long ms)
{
    struct timespec delay = { 0, ms * 1000000L };
    nanosleep(&delay, NULL);
}

/* As on the APIM: one announcement per interface of configuration 2, the
 * HID interface (held by the OEM iAP2 driver) first. */
static void announce_interfaces(void)
{
    static const unsigned order[3] = { 2, 0, 1 };
    int i;

    for (i = 0; i < 3; i++) {
        instance_object.iface = order[i];
        connection_object.funcs->insertion(&connection_object, &instance_object);
    }
}

/* late: the iPhone is plugged in after the probe has started. */
static void *announce_later(void *argument)
{
    (void)argument;
    pause_ms(500);
    announce_interfaces();
    return NULL;
}

int usbd_connect(usbd_connect_parm_t *parameters, struct usbd_connection **connection)
{
    if (parameters == NULL || parameters->funcs == NULL || parameters->ident == NULL ||
        parameters->ident->vendor != 0x05ac || parameters->evtprio == 0)
        return EINVAL;
    connection_object.funcs = parameters->funcs;
    *connection = &connection_object;
    instance_object.ident.vendor = 0x05ac;
    instance_object.ident.device = 0x12a8;
    instance_object.path = 1;
    instance_object.devno = 1;
    instance_object.config = 2;
    if (strcmp(scenario(), "late") == 0) {
        pthread_t thread;

        if (pthread_create(&thread, NULL, announce_later, NULL) == 0)
            pthread_detach(thread);
    } else if (strcmp(scenario(), "none") != 0) {
        announce_interfaces();
    }
    return EOK;
}

int usbd_disconnect(struct usbd_connection *connection)
{
    (void)connection;
#ifdef SYNCPLAY_FAKE_LIVE_OUT
    /* The probe closed its live clients before it disconnects. */
    if (live_threads_started) {
        pthread_join(live_threads[0], NULL);
        live_threads_started = 0;
    }
    if (player_thread_started) {
        pthread_join(live_threads[1], NULL);
        player_thread_started = 0;
    }
#endif
    return EOK;
}

int usbd_attach(struct usbd_connection *connection, usbd_device_instance_t *instance, size_t extra,
                struct usbd_device **device)
{
    (void)connection;
    (void)extra;
    if (strcmp(scenario(), "busy") == 0)
        return EBUSY;
    /* busyonce: every interface is busy during the first round. */
    if (strcmp(scenario(), "busyonce") == 0 && busy_returned < 3) {
        busy_returned++;
        return EBUSY;
    }
    /* selectorfail_enoent: the configuration 6 USBMUX interface answers
     * ENOENT, as on the APIM in the r9 run. */
    if (instance->config == 6 && instance->iface == 1 &&
        strcmp(scenario(), "selectorfail_enoent") == 0)
        return ENOENT;
    /* usbmux_ebusy: the USBMUX interface is busy for the callback attach. */
    if (instance->config == 6 && instance->iface == 1 &&
        strcmp(scenario(), "usbmux_ebusy") == 0)
        return EBUSY;
    if (instance->config == 6)
        config6_attached = 1;
    if (phase == 0 && instance->config == 2 && instance->iface == 2)
        return EBUSY;
    if (device_objects_used >= sizeof(device_objects) / sizeof(device_objects[0])) {
        fprintf(stderr, "fake: too many attaches\n");
        return ENOMEM;
    }
    *device = &device_objects[device_objects_used++];
    (*device)->attached = 1;
    return EOK;
}

/* Revision 24: on the APIM, closing a pipe after its device was detached
 * crashed in ldqnx.so.2 (r23). Report it, and a double detach. */
int usbd_detach(struct usbd_device *device)
{
    if (!device->attached)
        fprintf(stderr, "fake: device detached twice\n");
    device->attached = 0;
    return EOK;
}
int usbd_open_pipe(struct usbd_device *device, usbd_descriptors_t *descriptor, struct usbd_pipe **pipe)
{
    (void)device;
    if (descriptor == NULL)
        return EINVAL;
    if (descriptor->endpoint.bDescriptorType == 5) {
        /* selectorfail*: bulk pipes open only through a configuration 6 attach. */
        if (strncmp(scenario(), "selectorfail", 12) == 0 && !config6_attached)
            return EIO;
        switch (descriptor->endpoint.bEndpointAddress) {
        case 0x83:
            *pipe = &ncm_in_pipe;
            break;
        case 0x03:
            *pipe = &ncm_out_pipe;
            break;
        case 0x87:
            *pipe = &ncm_status_pipe;
            break;
        default:
            *pipe = (descriptor->endpoint.bEndpointAddress & 0x80) ? &bulk_in_pipe : &bulk_out_pipe;
            mux_broken = 0;
            break;
        }
        (*pipe)->open = 1;
        (*pipe)->device = device;
        return EOK;
    }
    pipe_object.open = 1;
    pipe_object.device = device;
    *pipe = &pipe_object;
    return EOK;
}

int usbd_select_interface(struct usbd_device *device, _Uint8t interface, _Uint8t alternate)
{
    (void)device;
    if (phase == 1 && active_config == 6 && interface == 4 && alternate == 1) {
        ncm_alternate_selected = 1;
        if (strcmp(scenario(), "ncmbreak") == 0)
            mux_broken = 1;
    }
    return EOK;
}

int usbd_setup_interrupt(struct usbd_urb *urb, _Uint32t flags, void *buffer, _Uint32t length)
{
    (void)flags;
    urb->bulk = 3;
    urb->buffer = buffer;
    urb->length = length;
    return EOK;
}

int usbd_setup_bulk(struct usbd_urb *urb, _Uint32t flags, void *buffer, _Uint32t length)
{
    urb->bulk = (flags & URB_DIR_IN) ? 1 : 2;
    urb->buffer = buffer;
    urb->length = length;
    return EOK;
}
int usbd_close_pipe(struct usbd_pipe *pipe)
{
    if (pipe->device != NULL && !pipe->device->attached)
        fprintf(stderr, "fake: pipe closed after its device was detached\n");
    pipe->open = 0;
    return EOK;
}

int usbd_abort_pipe(struct usbd_pipe *pipe)
{
    if (pipe->device != NULL && !pipe->device->attached)
        fprintf(stderr, "fake: pipe aborted after its device was detached\n");
    return EOK;
}
struct usbd_urb *usbd_alloc_urb(struct usbd_urb *link) { (void)link; return calloc(1, sizeof(struct usbd_urb)); }
struct usbd_urb *usbd_free_urb(struct usbd_urb *urb) { free(urb); return NULL; }
void *usbd_alloc(size_t size) { return calloc(1, size); }
void usbd_free(void *pointer) { free(pointer); }

int usbd_setup_vendor(struct usbd_urb *urb, _Uint32t flags, _Uint16t request, _Uint16t rtype,
                      _Uint16t value, _Uint16t index, void *buffer, _Uint32t length)
{
    (void)flags;
    urb->bulk = 0;
    urb->request = request;
    urb->rtype = rtype;
    urb->value = value;
    urb->index = index;
    urb->buffer = buffer;
    urb->length = length;
    return EOK;
}

static void *reenumerate(void *argument)
{
    (void)argument;
    pause_ms(100);
    connection_object.funcs->removal(&connection_object, &instance_object);
    phase = 1;
    instance_object.generation++;
    instance_object.config = 2;
    instance_object.iface = 0;
    pause_ms(100);
    connection_object.funcs->insertion(&connection_object, &instance_object);
    return NULL;
}

static size_t configuration6(uint8_t *out)
{
    static const uint8_t body[] = {
        9, 4, 0, 0, 3, 0x06, 0x01, 0x01, 0,
        9, 4, 1, 0, 2, 0xff, 0xfe, 0x02, 0,
        9, 4, 2, 0, 0, 0xff, 0xfd, 0x01, 0,
        9, 4, 3, 0, 1, 0x02, 0x0d, 0x00, 5,
        5, 0x24, 0x00, 0x10, 0x01,
        5, 0x24, 0x06, 3, 4,
        13, 0x24, 0x0f, 7, 0, 0, 0, 0, 0xea, 0x05, 0, 0, 0,
        7, 5, 0x87, 0x03, 16, 0, 9,
        9, 4, 4, 0, 0, 0x0a, 0x00, 0x01, 6,
        9, 4, 4, 1, 2, 0x0a, 0x00, 0x01, 6,
        7, 5, 0x83, 0x02, 0x00, 0x02, 0,
        7, 5, 0x03, 0x02, 0x00, 0x02, 0,
        9, 4, 5, 0, 1, 0x02, 0x0d, 0x00, 8,
        13, 0x24, 0x0f, 9, 0, 0, 0, 0, 0xea, 0x05, 0, 0, 0,
        9, 4, 6, 0, 0, 0x0a, 0x00, 0x01, 10,
        9, 4, 6, 1, 2, 0x0a, 0x00, 0x01, 10
    };
    size_t total = 9 + sizeof(body);

    out[0] = 9;
    out[1] = 2;
    out[2] = (uint8_t)total;
    out[3] = (uint8_t)(total >> 8);
    out[4] = 7;
    out[5] = 6;
    out[6] = 0;
    out[7] = 0xc0;
    out[8] = 250;
    memcpy(out + 9, body, sizeof(body));
    if (strcmp(scenario(), "nomac") == 0)
        out[9 + 9 * 4 + 5 + 5 + 3] = 0;
    return total;
}

static const char *fake_string(unsigned index)
{
    switch (index) {
    case 5: return "NCM Control";
    case 6: return "NCM Data";
    case 7: return iphone_host_mac_text;
    case 8: return "NCM Control 2";
    case 9: return "2E0000000001";
    case 10: return "NCM Data 2";
    default: return NULL;
    }
}

/* GET_DESCRIPTOR for configurations (index 5 is configuration 6) and
 * strings. Returns the length, or -1 to stall. */
static int fake_get_descriptor(unsigned value, uint8_t *out, unsigned length)
{
    uint8_t bytes[512];
    size_t size = 0;

    if ((value >> 8) == 2 && (value & 0xff) == 5 && phase == 1) {
        size = configuration6(bytes);
    } else if ((value >> 8) == 2 && (value & 0xff) < 5) {
        memset(bytes, 0, 9);
        bytes[0] = 9;
        bytes[1] = 2;
        bytes[2] = 9;
        bytes[5] = (uint8_t)((value & 0xff) + 1);
        size = 9;
    } else if ((value >> 8) == 3 && fake_string(value & 0xff) != NULL) {
        const char *text = fake_string(value & 0xff);
        size_t i;

        bytes[1] = 3;
        for (i = 0; text[i] != '\0'; i++) {
            bytes[2 + 2 * i] = (uint8_t)text[i];
            bytes[3 + 2 * i] = 0;
        }
        size = 2 + 2 * i;
        bytes[0] = (uint8_t)size;
    } else {
        return -1;
    }
    if (size > length)
        size = length;
    memcpy(out, bytes, size);
    return (int)size;
}

int usbd_io(struct usbd_urb *urb, struct usbd_pipe *pipe,
            void (*done)(struct usbd_urb *, struct usbd_pipe *, void *), void *handle, _Uint32t timeout)
{
    (void)timeout;
    urb->status = USBD_STATUS_CMP;
    urb->transferred = 0;
    urb->nostatus = 0;
    if (mux_broken && (pipe == &bulk_out_pipe || pipe == &bulk_in_pipe)) {
        /* Nothing reaches the iPhone and nothing comes back. */
        if (pipe == &bulk_in_pipe)
            urb->status = USBD_STATUS_TIMEOUT;
        else
            urb->transferred = urb->length;
    } else if (urb->bulk == 2 && pipe == &bulk_out_pipe && urb->length % 512 == 0) {
        /* Without a zero-length packet the iPhone would wait for more of a
         * transfer that fills whole 512-byte packets: drop it. */
        fprintf(stderr, "fake: bulk OUT of %u bytes needs a zero-length packet\n",
                (unsigned)urb->length);
        urb->transferred = urb->length;
    } else if (urb->bulk == 2 && pipe == &bulk_out_pipe) {
        device_receive(urb->buffer, urb->length);
        urb->transferred = urb->length;
    } else if (urb->bulk == 2 && pipe == &ncm_out_pipe && !ncm_accepts_out()) {
        urb->status = USBD_STATUS_TIMEOUT; /* NAKed until the timeout */
    } else if (urb->bulk == 2 && pipe == &ncm_out_pipe) {
        if (urb->length % 512 == 0)
            fprintf(stderr, "fake: NCM OUT of %u bytes needs a zero-length packet\n",
                    (unsigned)urb->length);
        else
            device_ncm_receive(urb->buffer, urb->length);
        urb->transferred = urb->length;
    } else if (urb->bulk == 1 && pipe == &ncm_in_pipe) {
        static int ncm_reads;

        if (ncm_reads++ == 0 && strcmp(scenario(), "ncmbreakread") == 0)
            mux_broken = 1;
        /* One queued NTB per transfer, as a device ends each with a short
         * packet. */
        static int partial_turn;
        const char *partial = getenv("SYNCPLAY_FAKE_NCM_PARTIAL");

        if (ncm_tx_count == 0 && partial && strcmp(partial, "junk") == 0 && urb->length > 100) {
            /* Revision 42: a timeout that claims bytes nobody sent. */
            memset(urb->buffer, 0x5a, 100);
            urb->transferred = 100;
            urb->status = USBD_STATUS_TIMEOUT;
        } else if (ncm_tx_count == 0 && partial && strcmp(partial, "full") == 0) {
            urb->transferred = urb->length; /* the whole buffer, on a timeout */
            urb->status = USBD_STATUS_TIMEOUT;
        } else if (ncm_tx_count == 0 && partial && strcmp(partial, "damage") == 0 && urb->length > 12) {
            /* A block start with an impossible header. */
            memset(urb->buffer, 0, 12);
            memcpy(urb->buffer, "NCMH", 4);
            urb->transferred = 12;
            urb->status = USBD_STATUS_TIMEOUT;
        } else if (ncm_tx_count == 0) {
            urb->status = USBD_STATUS_TIMEOUT;
            if (partial && strcmp(partial, "nostatus") == 0) {
                /* Revision 43: as the APIM reported (status 0x06000000),
                 * an idle read whose status cannot be read. */
                urb->status = USBD_STATUS_CMP_ERR | USBD_STATUS_TIMEOUT;
                urb->nostatus = 1;
            }
        } else if (partial && (*partial == '1' || strcmp(partial, "nostatus") == 0) &&
                   ncm_tx[0].size > 64 &&
                   ncm_tx[0].size <= urb->length && (partial_turn++ & 1) == 0) {
            /* Revision 41: the read times out with half a block in (as
             * on the APIM); the rest comes with the next read. */
            size_t half = ncm_tx[0].size / 2;

            memcpy(urb->buffer, ncm_tx[0].bytes, half);
            memmove(ncm_tx[0].bytes, ncm_tx[0].bytes + half, ncm_tx[0].size - half);
            ncm_tx[0].size -= half;
            urb->transferred = (_Uint32t)half;
            urb->status = USBD_STATUS_TIMEOUT;
            if (*partial == 'n') {
                /* Revision 43: the same half block, but usbd_urb_status
                 * fails; the bytes are still in the buffer. */
                urb->status = USBD_STATUS_CMP_ERR | USBD_STATUS_TIMEOUT;
                urb->nostatus = 1;
            }
        } else if (ncm_tx[0].size > urb->length) {
            urb->status = USBD_STATUS_CMP_ERR;
        } else {
            unsigned i;

            memcpy(urb->buffer, ncm_tx[0].bytes, ncm_tx[0].size);
            urb->transferred = (_Uint32t)ncm_tx[0].size;
            for (i = 1; i < ncm_tx_count; i++)
                ncm_tx[i - 1] = ncm_tx[i];
            ncm_tx_count--;
        }
    } else if (urb->bulk == 1 && pipe == &bulk_in_pipe) {
        size_t size = device_tx_size < urb->length ? device_tx_size : urb->length;

        if (size == 0) {
            urb->status = USBD_STATUS_TIMEOUT;
        } else {
            memcpy(urb->buffer, device_tx, size);
            memmove(device_tx, device_tx + size, device_tx_size - size);
            device_tx_size -= size;
            urb->transferred = (_Uint32t)size;
        }
    } else if (urb->bulk == 3 && pipe == &ncm_status_pipe) {
        /* NETWORK_CONNECTION: disconnected at first, connected once the
         * link has opened. */
        if (ncm_status_sent < 2 && (ncm_status_sent == 0 || ncm_link_open) && urb->length >= 8) {
            memset(urb->buffer, 0, 8);
            urb->buffer[0] = 0xa1;
            urb->buffer[2] = (unsigned char)ncm_status_sent;
            urb->buffer[4] = 3;
            urb->transferred = 8;
            ncm_status_sent++;
        } else {
            urb->status = USBD_STATUS_TIMEOUT;
        }
    } else if (urb->bulk != 0) {
        urb->status = USBD_STATUS_CMP_ERR | USBD_STATUS_STALL;
    } else if (urb->rtype == 0x80 && urb->request == 0x06) {
        int size = fake_get_descriptor(urb->value, urb->buffer, urb->length);

        if (size < 0)
            urb->status = USBD_STATUS_CMP_ERR | USBD_STATUS_STALL;
        else
            urb->transferred = (_Uint32t)size;
    } else if (urb->rtype == 0x80 && urb->request == 0x08 && urb->length >= 1) {
        urb->buffer[0] = (unsigned char)active_config;
        urb->transferred = 1;
    } else if (urb->rtype == 0xc0 && urb->request == 0x45 && urb->length >= 4) {
        static const unsigned char mode[4] = { 3, 3, 3, 0 };
        memcpy(urb->buffer, mode, 4);
        urb->buffer[0] = phase == 0 ? 3 : 5;
        urb->transferred = 4;
    } else if (urb->rtype == 0xc0 && urb->request == 0x52 && urb->value == 0 &&
               urb->index == 4 && urb->length == 1) {
        if (strcmp(scenario(), "reject") == 0) {
            urb->status = USBD_STATUS_CMP_ERR | USBD_STATUS_STALL;
        } else {
            pthread_t thread;

            urb->buffer[0] = 1;
            urb->transferred = 1;
            if (strcmp(scenario(), "noreenum") != 0 &&
                pthread_create(&thread, NULL, reenumerate, NULL) == 0)
                pthread_detach(thread);
        }
    } else {
        urb->status = USBD_STATUS_CMP_ERR | USBD_STATUS_STALL;
    }
    /* nocallback models a library whose completion callbacks never run while
     * the URB status still records the result. */
    if (strcmp(scenario(), "nocallback") != 0)
        done(urb, pipe, handle);
    return EOK;
}

int usbd_urb_status(struct usbd_urb *urb, _Uint32t *status, _Uint32t *length)
{
    *status = urb->status;
    *length = urb->transferred;
    return urb->nostatus ? EIO : EOK;
}

usbd_descriptors_t *usbd_parse_descriptors(struct usbd_device *device, struct usbd_desc_node *root,
                                           _Uint8t type, int index, struct usbd_desc_node **node)
{
    (void)device;
    (void)root;
    (void)index;
    (void)node;
    return type == 0x01 ? &descriptor_union : NULL;
}

usbd_device_descriptor_t *usbd_device_descriptor(struct usbd_device *device, struct usbd_desc_node **node)
{
    (void)node;
    if (!device->attached)
        return NULL;
    device_descriptor.idProduct = 0x12a8;
    device_descriptor.bcdDevice = 0x1606;
    device_descriptor.bNumConfigurations = phase == 0 ? 4 : 6;
    device_descriptor.iSerialNumber = 3;
    return &device_descriptor;
}

usbd_configuration_descriptor_t *usbd_configuration_descriptor(struct usbd_device *device, _Uint8t value,
                                                               struct usbd_desc_node **node)
{
    size_t i;
    int count = 0, last = -1;

    (void)device;
    (void)node;
    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (table[i].phase <= phase && table[i].configuration == value &&
            table[i].interface != last) {
            count++;
            last = table[i].interface;
        }
    }
    if (count == 0)
        return NULL;
    configuration_descriptor.bConfigurationValue = value;
    configuration_descriptor.bNumInterfaces = (_Uint8t)count;
    return &configuration_descriptor;
}

usbd_interface_descriptor_t *usbd_interface_descriptor(struct usbd_device *device, _Uint8t value,
                                                       _Uint8t interface, _Uint8t alternate,
                                                       struct usbd_desc_node **node)
{
    size_t i;

    (void)device;
    (void)node;
    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        const struct interface_entry *entry = &table[i];

        if (entry->phase <= phase && entry->configuration == value &&
            entry->interface == interface && entry->alternate == alternate) {
            interface_descriptor.bInterfaceNumber = interface;
            interface_descriptor.bAlternateSetting = alternate;
            interface_descriptor.bInterfaceClass = entry->cls;
            interface_descriptor.bInterfaceSubClass = entry->subclass;
            interface_descriptor.bInterfaceProtocol = entry->protocol;
            interface_descriptor.bNumEndpoints = entry->endpoints;
            return &interface_descriptor;
        }
    }
    return NULL;
}

int usbd_select_config(struct usbd_device *device, _Uint8t value)
{
    (void)device;
    if (strcmp(scenario(), "selectbusy") == 0)
        return EBUSY;
    if (phase == 0 || value < 5)
        return EINVAL;
    active_config = value;
    instance_object.config = value;
    /* As on the APIM: one announcement per configuration 6 interface. */
    for (instance_object.iface = 0; instance_object.iface < 7; instance_object.iface++)
        connection_object.funcs->insertion(&connection_object, &instance_object);
    return EOK;
}

/* The fake treats the endpoint argument as an address: the USBMUX interface
 * of configurations 5 and 6 has bulk IN 0x81 and bulk OUT 0x02. */
usbd_endpoint_descriptor_t *usbd_endpoint_descriptor(struct usbd_device *device, _Uint8t value,
                                                     _Uint8t interface, _Uint8t alternate,
                                                     _Uint8t endpoint, struct usbd_desc_node **node)
{
    (void)device;
    (void)node;
    if (phase == 1 && value == 6 && interface == 4 && alternate == 1)
        return endpoint == 0x83 ? &ncm_endpoint_in : endpoint == 0x03 ? &ncm_endpoint_out : NULL;
    if (phase == 1 && value == 6 && interface == 3 && alternate == 0)
        return endpoint == 0x87 ? &ncm_endpoint_status : NULL;
    if (phase == 0 || value < 5 || interface != 1 || alternate != 0 ||
        (endpoint != 0x81 && endpoint != 0x02))
        return NULL;
    return endpoint == 0x81 ? &endpoint_in : &endpoint_out;
}
