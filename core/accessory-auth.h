#ifndef SYNCPLAY_ACCESSORY_AUTH_H
#define SYNCPLAY_ACCESSORY_AUTH_H

#include <stddef.h>
#include <stdint.h>

enum syncplay_auth_operation {
    SYNCPLAY_AUTH_READ_CERTIFICATE,
    SYNCPLAY_AUTH_SIGN_CHALLENGE
};

enum syncplay_auth_result {
    SYNCPLAY_AUTH_OK,
    SYNCPLAY_AUTH_UNAVAILABLE,
    SYNCPLAY_AUTH_INVALID_REQUEST,
    SYNCPLAY_AUTH_PROVIDER_FAILED,
    SYNCPLAY_AUTH_INVALID_RESPONSE
};

/* The provider owns its key and handles the signing scheme. A zero return must
 * identify a nonempty response in the caller's buffer. */
struct syncplay_auth_provider {
    void *context;
    int (*respond)(void *context, enum syncplay_auth_operation operation,
                   const uint8_t *challenge, size_t challenge_size,
                   uint8_t *response, size_t capacity, size_t *written);
};

/* A certificate request has no challenge. A signing request has a nonempty
 * challenge. Only a successful request makes the response bytes usable. */
enum syncplay_auth_result syncplay_auth_request(
    const struct syncplay_auth_provider *provider,
    enum syncplay_auth_operation operation,
    const uint8_t *challenge, size_t challenge_size,
    uint8_t *response, size_t capacity, size_t *written);

#endif
