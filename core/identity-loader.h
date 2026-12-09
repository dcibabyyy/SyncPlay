/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * On-target loader for the owner's accessory identity: one PKCS#8 private
 * key (*.pk8) and one PKCS#7 certificate container (*.p7b) that the owner
 * copies into a folder on their own drive. The bytes go to
 * core/local-identity-provider.c and are wiped afterwards. Nothing here
 * prints, logs or copies identity material; failures are reported as short
 * fixed words only. */
#ifndef SYNCPLAY_IDENTITY_LOADER_H
#define SYNCPLAY_IDENTITY_LOADER_H

#include <stddef.h>
#include <stdint.h>

#include "accessory-auth.h"

enum { SYNCPLAY_IDENTITY_MAX_FILE = 16384 };

struct syncplay_identity_files {
    uint8_t key[SYNCPLAY_IDENTITY_MAX_FILE];
    size_t key_size;
    uint8_t certificate[SYNCPLAY_IDENTITY_MAX_FILE];
    size_t certificate_size;
};

/* Read the only *.pk8 and the only *.p7b in directory (extensions in any
 * case). Returns 0, or -1 with *problem set to "directory_missing",
 * "key_missing", "certificate_missing", "several_keys",
 * "several_certificates", "read_failed" or "too_large". */
int syncplay_identity_load(const char *directory, struct syncplay_identity_files *files,
                           const char **problem);

/* Wipe the buffers. */
void syncplay_identity_clear(struct syncplay_identity_files *files);

/* Check that the provider's key matches the first certificate in the
 * PKCS#7 container: sign a random 32-byte digest through the provider and
 * verify the 64-byte r||s signature with the certificate's public key.
 * Returns 0, or -1 with *problem set to "certificate_unparsable",
 * "certificate_not_ec", "sign_failed" or "signature_mismatch". */
int syncplay_identity_self_check(const struct syncplay_auth_provider *provider,
                                 const uint8_t *certificate_p7b, size_t certificate_size,
                                 const char **problem);

#endif
