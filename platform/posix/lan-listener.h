#ifndef SYNCPLAY_LAN_LISTENER_H
#define SYNCPLAY_LAN_LISTENER_H

#include <netinet/in.h>
#include <stdint.h>

/* Open a TCP listener on an assigned IPv4 address. Ports use host byte order.
 * Pass port zero to let the OS pick one. The caller closes the returned socket.
 * On failure this returns -1, sets errno, and leaves bound_port zero if supplied. */
int syncplay_lan_listen_ipv4(const struct in_addr *address, uint16_t port,
                             uint16_t *bound_port);

#endif
