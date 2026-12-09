#define _POSIX_C_SOURCE 200112L

#include "lan-listener.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int readable_before(int fd, time_t deadline)
{
    struct timespec now;
    struct timeval wait;
    fd_set readers;

    if (fd >= FD_SETSIZE || clock_gettime(CLOCK_MONOTONIC, &now) != 0 ||
        now.tv_sec >= deadline) {
        return 0;
    }
    FD_ZERO(&readers);
    FD_SET(fd, &readers);
    wait.tv_sec = deadline - now.tv_sec;
    wait.tv_usec = 0;
    return select(fd + 1, &readers, NULL, NULL, &wait) > 0;
}

static int send_all(int fd, const char *data, size_t size)
{
    while (size > 0) {
        ssize_t written = send(fd, data, size, 0);
        if (written <= 0)
            return -1;
        data += written;
        size -= (size_t)written;
    }
    return 0;
}

static int check_local_connection(const struct in_addr *address, time_t deadline)
{
    struct sockaddr_in destination = { 0 }, source = { 0 }, peer = { 0 };
    socklen_t source_size = sizeof(source), peer_size = sizeof(peer);
    uint16_t port;
    int listener = syncplay_lan_listen_ipv4(address, 0, &port);
    int client = -1;
    int accepted = -1;
    int passed = 0;

    if (listener == -1)
        return 0;
    client = socket(AF_INET, SOCK_STREAM, 0);
    if (client == -1)
        goto done;

    destination.sin_family = AF_INET;
    destination.sin_addr = *address;
    destination.sin_port = htons(port);
#ifdef __QNXNTO__
    destination.sin_len = sizeof(destination);
#endif
    if (fcntl(client, F_SETFL, O_NONBLOCK) == -1)
        goto done;
    if (connect(client, (const struct sockaddr *)&destination, sizeof(destination)) == -1 &&
        errno != EINPROGRESS && errno != EWOULDBLOCK)
        goto done;
    if (!readable_before(listener, deadline) ||
        getsockname(client, (struct sockaddr *)&source, &source_size) == -1)
        goto done;

    accepted = accept(listener, (struct sockaddr *)&peer, &peer_size);
    passed = accepted != -1 && source.sin_port != 0 &&
             peer.sin_port == source.sin_port && peer.sin_addr.s_addr == source.sin_addr.s_addr;

done:
    if (accepted != -1)
        close(accepted);
    if (client != -1)
        close(client);
    close(listener);
    return passed;
}

static int answer(int fd, time_t deadline, int *saw_data)
{
    static const char path[] = "GET /syncplay-check HTTP" "/1.";
    static const char found[] =
        "HTTP" "/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: 22\r\n\r\n"
        "SyncPlay: link passed\n";
    static const char missing[] =
        "HTTP" "/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
    char request[2048] = {0};
    size_t length = 0;

    while (length < sizeof(request) - 1 && readable_before(fd, deadline)) {
        ssize_t received = recv(fd, request + length, sizeof(request) - 1 - length, 0);
        if (received <= 0)
            break;
        if (!*saw_data) {
            *saw_data = 1;
            puts("peer_data=received");
            fflush(stdout);
        }
        length += (size_t)received;
        request[length] = '\0';
        if (strstr(request, "\r\n\r\n")) {
            const char *version = request + sizeof(path) - 1;
            if (strncmp(request, path, sizeof(path) - 1) == 0 &&
                (version[0] == '0' || version[0] == '1') &&
                version[1] == '\r' && version[2] == '\n') {
                return send_all(fd, found, sizeof(found) - 1) == 0;
            }
            (void)send_all(fd, missing, sizeof(missing) - 1);
            break;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    struct in_addr address;
    struct timespec now;
    char *end;
    unsigned long port;
    uint16_t bound_port;
    uint32_t ipv4;
    time_t deadline;
    int listener;
    int saw_client = 0;
    int saw_data = 0;

    if (argc != 3 || inet_pton(AF_INET, argv[1], &address) != 1 ||
        argv[2][0] < '0' || argv[2][0] > '9') {
        fprintf(stderr, "Usage: syncplay-http-link IPv4 port\n");
        return 2;
    }
    errno = 0;
    port = strtoul(argv[2], &end, 10);
    ipv4 = ntohl(address.s_addr);
    if (errno != 0 || *end != '\0' || port > 65535 ||
        (ipv4 != 0x7f000001U && (ipv4 >> 24) != 10U &&
         (ipv4 >> 20) != 0xac1U && (ipv4 >> 16) != 0xc0a8U)) {
        fprintf(stderr, "Pass a private, assigned IPv4 address and a valid TCP port.\n");
        return 2;
    }

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        perror("initialize link probe");
        return 1;
    }
    listener = syncplay_lan_listen_ipv4(&address, (uint16_t)port, &bound_port);
    if (listener == -1) {
        perror("open link listener");
        return 1;
    }
    puts(check_local_connection(&address, now.tv_sec + 3) ?
         "local_tcp=passed" : "local_tcp=failed");
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        perror("initialize link probe");
        close(listener);
        return 1;
    }
    printf("Open http://%s:%u/syncplay-check\n", argv[1], (unsigned)bound_port);
    fflush(stdout);
    deadline = now.tv_sec + 60;

    while (readable_before(listener, deadline)) {
        int client = accept(listener, NULL, NULL);
        int passed;
        if (client == -1)
            break;
        if (!saw_client) {
            saw_client = 1;
            puts("peer_tcp=accepted");
            fflush(stdout);
        }
        passed = answer(client, deadline, &saw_data);
        close(client);
        if (passed) {
            close(listener);
            puts("SyncPlay: link passed");
            return 0;
        }
    }
    close(listener);
    if (!saw_client)
        puts("peer_tcp=none");
    puts("SyncPlay: link test ended without a matching request.");
    return 1;
}
