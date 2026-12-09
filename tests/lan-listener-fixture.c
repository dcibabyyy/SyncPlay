#include "lan-listener.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void)
{
    const struct in_addr loopback = { htonl(INADDR_LOOPBACK) };
    const struct in_addr wildcard = { htonl(INADDR_ANY) };
    const struct in_addr multicast = { htonl(0xe00000fbU) };
    struct sockaddr_in endpoint = { 0 };
    socklen_t size = sizeof(endpoint);
    uint16_t port, unused_port;
    char received;
    int listener, client, peer;

    listener = syncplay_lan_listen_ipv4(&loopback, 0, &port);
    assert(listener >= 0 && port != 0);
    assert(getsockname(listener, (struct sockaddr *)&endpoint, &size) == 0);
    assert(endpoint.sin_addr.s_addr == loopback.s_addr && ntohs(endpoint.sin_port) == port);
    assert(syncplay_lan_listen_ipv4(&loopback, port, &unused_port) == -1);
    assert(errno == EADDRINUSE && unused_port == 0);
    assert(syncplay_lan_listen_ipv4(&wildcard, 0, &unused_port) == -1);
    assert(errno == EINVAL && unused_port == 0);
    assert(syncplay_lan_listen_ipv4(&multicast, 0, &unused_port) == -1);
    assert(errno == EINVAL && unused_port == 0);

    client = socket(AF_INET, SOCK_STREAM, 0);
    assert(client >= 0);
    assert(connect(client, (struct sockaddr *)&endpoint, size) == 0);
    peer = accept(listener, NULL, NULL);
    assert(peer >= 0);
    assert(write(client, "S", 1) == 1);
    assert(read(peer, &received, 1) == 1 && received == 'S');
    close(peer);
    close(client);
    close(listener);

    puts("Scoped TCP listener passed: local transfer, port collision, wildcard and multicast rejection.");
    return 0;
}
