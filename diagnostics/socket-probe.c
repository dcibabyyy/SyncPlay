#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int probe(int type, const char *key)
{
    int descriptor = socket(AF_INET, type, 0);
    if (descriptor < 0) {
        printf("%s=unavailable\n", key);
        return 1;
    }
    if (close(descriptor) != 0) {
        printf("%s=close_failed\n", key);
        return 1;
    }
    printf("%s=available\n", key);
    return 0;
}

static int report_bluetooth_socket(void)
{
    const char *result;
#ifdef AF_BLUETOOTH
    int descriptor = socket(AF_BLUETOOTH, SOCK_STREAM, 0);

    if (descriptor >= 0)
        result = close(descriptor) == 0 ? "available" : "close_failed";
    else if (errno == EAFNOSUPPORT)
        result = "family_unsupported";
    else if (errno == EPROTONOSUPPORT || errno == EPROTOTYPE || errno == ESOCKTNOSUPPORT)
        result = "default_stream_unsupported";
    else if (errno == EACCES || errno == EPERM)
        result = "permission_denied";
    else
        result = "unavailable";
#else
    result = "family_not_in_headers";
#endif
    printf("bluetooth_default_stream_socket=%s\n", result);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--identity") == 0) {
        printf("native_uid=%lu\nnative_euid=%lu\nnative_gid=%lu\nnative_egid=%lu\n",
               (unsigned long)getuid(), (unsigned long)geteuid(),
               (unsigned long)getgid(), (unsigned long)getegid());
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--bluetooth") == 0)
        return report_bluetooth_socket();
    if (argc != 1)
        return 2;

    int tcp_result = probe(SOCK_STREAM, "inet_stream_socket");
    int udp_result = probe(SOCK_DGRAM, "inet_datagram_socket");
    return tcp_result || udp_result;
}
