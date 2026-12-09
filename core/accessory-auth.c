#include "accessory-auth.h"

enum syncplay_auth_result syncplay_auth_request(
    const struct syncplay_auth_provider *provider,
    enum syncplay_auth_operation operation,
    const uint8_t *challenge, size_t challenge_size,
    uint8_t *response, size_t capacity, size_t *written)
{
    size_t response_size = 0;

    if (written == NULL) {
        return SYNCPLAY_AUTH_INVALID_REQUEST;
    }
    *written = 0;
    if (response == NULL || capacity == 0) {
        return SYNCPLAY_AUTH_INVALID_REQUEST;
    }

    switch (operation) {
    case SYNCPLAY_AUTH_READ_CERTIFICATE:
        if (challenge != NULL || challenge_size != 0) {
            return SYNCPLAY_AUTH_INVALID_REQUEST;
        }
        break;
    case SYNCPLAY_AUTH_SIGN_CHALLENGE:
        if (challenge == NULL || challenge_size == 0) {
            return SYNCPLAY_AUTH_INVALID_REQUEST;
        }
        break;
    default:
        return SYNCPLAY_AUTH_INVALID_REQUEST;
    }

    if (provider == NULL || provider->respond == NULL) {
        return SYNCPLAY_AUTH_UNAVAILABLE;
    }
    if (provider->respond(provider->context, operation, challenge, challenge_size,
                          response, capacity, &response_size) != 0) {
        return SYNCPLAY_AUTH_PROVIDER_FAILED;
    }
    if (response_size == 0 || response_size > capacity) {
        return SYNCPLAY_AUTH_INVALID_RESPONSE;
    }

    *written = response_size;
    return SYNCPLAY_AUTH_OK;
}
