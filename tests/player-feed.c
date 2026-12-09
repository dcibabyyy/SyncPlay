/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Revision 38: a stand-in for the probe's player port, for
 * tests/dce-test-fixture.sh. Listens on 127.0.0.1:PORT, accepts one
 * player, and sends the records the probe sends ('S','P', type, 0, a
 * 32-bit big-endian length, the payload): the app's view (on, at
 * 57,68 686x412), then every access unit of CLIP as 'F' records, then the
 * view off, waits HOLD_MS, and closes. Usage: player-feed PORT CLIP HOLD_MS
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int send_all(int fd, const uint8_t *p, size_t n)
{
    while (n > 0) {
        ssize_t sent = send(fd, p, n, 0);

        if (sent <= 0)
            return -1;
        p += sent;
        n -= (size_t)sent;
    }
    return 0;
}

static int record(int fd, uint8_t type, const uint8_t *payload, uint32_t size)
{
    uint8_t head[8] = { 'S', 'P', type, 0, (uint8_t)(size >> 24), (uint8_t)(size >> 16),
                        (uint8_t)(size >> 8), (uint8_t)size };

    return send_all(fd, head, sizeof(head)) || send_all(fd, payload, size) ? -1 : 0;
}

static int view(int fd, int on, int x, int y, int w, int h)
{
    int v[5] = { on, x, y, w, h }, i;
    uint8_t p[20];

    for (i = 0; i < 5; i++) {
        p[4 * i] = (uint8_t)((unsigned)v[i] >> 24);
        p[4 * i + 1] = (uint8_t)((unsigned)v[i] >> 16);
        p[4 * i + 2] = (uint8_t)((unsigned)v[i] >> 8);
        p[4 * i + 3] = (uint8_t)v[i];
    }
    return record(fd, 'V', p, sizeof(p));
}

static void pause_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

    nanosleep(&ts, NULL);
}

int main(int argc, char **argv)
{
    static uint8_t clip[4 * 1024 * 1024];
    struct sockaddr_in address;
    size_t size, i, start = 0;
    unsigned frames = 0, asked = 0;
    int one = 1, listener, fd;
    FILE *f;

    if (argc != 4 || (f = fopen(argv[2], "rb")) == NULL)
        return 2;
    size = fread(clip, 1, sizeof(clip), f);
    fclose(f);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    (void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)atoi(argv[1]));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(listener, 1) != 0)
        return 3;
    fd = accept(listener, NULL, NULL);
    close(listener);
    if (fd < 0)
        return 4;
    if (view(fd, 1, 57, 68, 686, 412) != 0)
        return 5;
    /* Access units: from one delimiter (00 00 00 01 09) to the next. */
    for (i = 4; i + 5 <= size; i++) {
        if (clip[i] == 0 && clip[i + 1] == 0 && clip[i + 2] == 0 && clip[i + 3] == 1 &&
            (clip[i + 4] & 0x1f) == 9) {
            if (record(fd, 'F', clip + start, (uint32_t)(i - start)) != 0)
                return 6;
            frames++;
            start = i;
            pause_ms(5);
        }
    }
    if (record(fd, 'F', clip + start, (uint32_t)(size - start)) != 0)
        return 6;
    frames++;
    pause_ms(200);
    if (view(fd, 0, 0, 0, 0, 0) != 0)
        return 7;
    pause_ms(atol(argv[3]));
    /* Revision 39: key frame requests from the player ('K'). */
    {
        uint8_t in[64];
        ssize_t got, i;

        while ((got = recv(fd, in, sizeof(in), MSG_DONTWAIT)) > 0)
            for (i = 0; i < got; i++)
                asked += in[i] == 'K';
    }
    close(fd);
    if (asked > 0)
        printf("feed=sent frames:%u asked:%u\n", frames, asked);
    else
        printf("feed=sent frames:%u\n", frames);
    return 0;
}
