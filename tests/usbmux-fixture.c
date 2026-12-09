#include "usbmux.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    static const uint8_t version[20] = { 0, 0, 0, 0, 0, 0, 0, 20, 0, 0, 0, 2 };
    uint8_t buffer[1024], tcp[256];
    struct syncplay_usbmux_frame frame;
    struct syncplay_tcp_segment segment, decoded;
    size_t size, consumed, tcp_size;
    long body;
    char value[64];
    static const char reply[] =
        "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>\n"
        "\t<key>Request</key>\n\t<string>QueryType</string>\n"
        "\t<key>Type</key>\n\t<string>com.apple.mobile.lockdown</string>\n"
        "\t<key>Empty</key><string></string><key>Bad</key><integer>1</integer>\n"
        "</dict></plist>\n";

    assert(syncplay_usbmux_version_request(buffer, 19) == 0);
    assert(syncplay_usbmux_version_request(buffer, sizeof(buffer)) == 20);
    assert(memcmp(buffer, version, 20) == 0);
    assert(syncplay_usbmux_decode_frame(buffer, 19, 4096, &frame, &consumed) == 0);
    assert(syncplay_usbmux_decode_frame(buffer, 20, 4096, &frame, &consumed) == 1);
    assert(consumed == 20 && frame.protocol == 0 && frame.word8 == 2 && frame.payload_size == 12);

    /* A v2 setup frame: proto 2, length 17, 0xfeedface, seq 3, ack 0xffff. */
    size = syncplay_usbmux_encode_frame(SYNCPLAY_USBMUX_PROTOCOL_SETUP, 3, 0xffff,
                                        (const uint8_t *)"\x07", 1, buffer, sizeof(buffer));
    assert(size == 17);
    assert(buffer[3] == 2 && buffer[7] == 17 && buffer[8] == 0xfe && buffer[9] == 0xed &&
           buffer[10] == 0xfa && buffer[11] == 0xce && buffer[13] == 3 && buffer[14] == 0xff &&
           buffer[16] == 0x07);
    assert(syncplay_usbmux_encode_frame(2, 0, 0, NULL, 1, buffer, sizeof(buffer)) == 0);
    assert(syncplay_usbmux_encode_frame(2, 0, 0, buffer, 10, buffer, 20) == 0);

    /* TCP SYN to lockdown, then decode it back inside a frame. */
    memset(&segment, 0, sizeof(segment));
    segment.source_port = 1;
    segment.destination_port = SYNCPLAY_USBMUX_LOCKDOWN_PORT;
    segment.flags = SYNCPLAY_TCP_SYN;
    tcp_size = syncplay_tcp_encode(&segment, tcp, sizeof(tcp));
    assert(tcp_size == 20 && tcp[2] == 0xf2 && tcp[3] == 0x7e && tcp[12] == 0x50 &&
           tcp[13] == 0x02 && tcp[14] == 0x02 && tcp[15] == 0x00);
    size = syncplay_usbmux_encode_frame(SYNCPLAY_USBMUX_PROTOCOL_TCP, 0, 0, tcp, tcp_size,
                                        buffer, sizeof(buffer));
    /* Split delivery: the decoder waits for the whole frame. */
    assert(syncplay_usbmux_decode_frame(buffer, size - 1, 4096, &frame, &consumed) == 0);
    assert(syncplay_usbmux_decode_frame(buffer, size, 4096, &frame, &consumed) == 1);
    assert(frame.protocol == 6 && frame.payload_size == 20 && consumed == size);
    assert(syncplay_tcp_decode(frame.payload, frame.payload_size, &decoded) == 0);
    assert(decoded.destination_port == 62078 && decoded.flags == SYNCPLAY_TCP_SYN &&
           decoded.data_size == 0);
    assert(syncplay_tcp_decode(frame.payload, 19, &decoded) == -1);
    assert(syncplay_usbmux_decode_frame(buffer, size, size - 1, &frame, &consumed) == -1);
    buffer[7] = 4;
    assert(syncplay_usbmux_decode_frame(buffer, size, 4096, &frame, &consumed) == -1);

    /* Lockdown request and reply parsing. */
    size = syncplay_lockdown_request("SyncPlay", "GetValue", "ProductVersion", buffer, sizeof(buffer));
    assert(size > 4);
    body = syncplay_lockdown_message_size(buffer, size, 4096);
    assert(body == (long)size - 4);
    assert(syncplay_lockdown_message_size(buffer, size - 1, 4096) == 0);
    assert(syncplay_lockdown_message_size(buffer, size, 10) == -1);
    assert(strstr((const char *)buffer + 4, "<key>Key</key>\n\t<string>ProductVersion</string>") != NULL);
    assert(strstr((const char *)buffer + 4, "<string>GetValue</string>") != NULL);
    assert(syncplay_lockdown_request("SyncPlay", "QueryType", NULL, buffer, 40) == 0);

    assert(syncplay_plist_string(reply, sizeof(reply) - 1, "Type", value, sizeof(value)) == 0);
    assert(strcmp(value, "com.apple.mobile.lockdown") == 0);
    assert(syncplay_plist_string(reply, sizeof(reply) - 1, "Empty", value, sizeof(value)) == 0 &&
           value[0] == '\0');
    assert(syncplay_plist_string(reply, sizeof(reply) - 1, "Bad", value, sizeof(value)) == -1);
    assert(syncplay_plist_string(reply, sizeof(reply) - 1, "Missing", value, sizeof(value)) == -1);
    assert(syncplay_plist_string(reply, sizeof(reply) - 1, "Type", value, 5) == -1);
    puts("USBMUX, TCP segment and lockdown codec passed framing, split, bound and plist checks.");
    return 0;
}
