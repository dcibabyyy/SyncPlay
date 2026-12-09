#include "lan-listener.h"

#include <errno.h>
#include <stddef.h>
#include <sys/socket.h>
#include <unistd.h>

int syncplay_lan_listen_ipv4(const struct in_addr *address, uint16_t port,
                             uint16_t *bound_port)
{
    struct sockaddr_in endpoint = { 0 };
    socklen_t size = sizeof(endpoint);
    int listener;

    if (bound_port == NULL) {
        errno = EINVAL;
        return -1;
    }
    *bound_port = 0;
    if (address == NULL || address->s_addr == htonl(INADDR_ANY) ||
        address->s_addr == htonl(INADDR_BROADCAST) ||
        IN_MULTICAST(ntohl(address->s_addr))) {
        errno = EINVAL;
        return -1;
    }

    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener == -1) {
        return -1;
    }
    endpoint.sin_family = AF_INET;
    endpoint.sin_addr = *address;
    endpoint.sin_port = htons(port);
    if (bind(listener, (const struct sockaddr *)&endpoint, sizeof(endpoint)) == -1 ||
        listen(listener, SOMAXCONN) == -1 ||
        getsockname(listener, (struct sockaddr *)&endpoint, &size) == -1) {
        int saved_errno = errno;
        close(listener);
        errno = saved_errno;
        return -1;
    }
    *bound_port = ntohs(endpoint.sin_port);
    return listener;
}
