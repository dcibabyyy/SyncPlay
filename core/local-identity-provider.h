#ifndef SYNCPLAY_LOCAL_IDENTITY_PROVIDER_H
#define SYNCPLAY_LOCAL_IDENTITY_PROVIDER_H

#include "accessory-auth.h"

/* A concrete syncplay_auth_provider backed by a local software identity,
 * mirroring DiPlay's LocalMfiAuthenticationClient and OpenXPlay-Relay's
 * local_mfi_authentication_client:
 *
 *   SYNCPLAY_AUTH_READ_CERTIFICATE -> the whole PKCS#7 SignedData blob that
 *       holds the single accessory certificate (what the iAP2 layer sends as
 *       the 0xaa01 certificate payload).
 *
 *   SYNCPLAY_AUTH_SIGN_CHALLENGE -> expects an already-computed 32-byte
 *       digest, signs it raw (no hashing, NONEwithECDSA equivalent) with the
 *       P-256 key and writes the 64-byte r||s signature (what the iAP2 layer
 *       sends as the 0xaa03 response payload).
 *
 * init() copies both buffers, so the caller may release them afterwards.
 * Returns 0 on success and -1 on any failure (bad arguments, allocation
 * failure, unparsable or non-EC key). destroy() releases the owned key and
 * buffers; it is safe to call even when init() failed.
 */
int syncplay_local_identity_provider_init(
    struct syncplay_auth_provider *provider,
    const unsigned char *private_key_pkcs8, size_t private_key_pkcs8_size,
    const unsigned char *certificate_p7b, size_t certificate_p7b_size);

void syncplay_local_identity_provider_destroy(
    struct syncplay_auth_provider *provider);

#endif
