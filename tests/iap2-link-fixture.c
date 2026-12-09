/* Synthetic peer tests for the accessory-side iAP2 link engine. The peer
 * frames are built with the separately tested frame codec. No device,
 * transport or identity is involved. */
#include "iap2-link.h"
#include "iap2-link-frame.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct syncplay_iap2_link link;

struct delivery {
    unsigned count;
    uint8_t session;
    size_t size;
    uint8_t payload[64];
};

static void deliver(void *context, uint8_t session, const uint8_t *payload, size_t size)
{
    struct delivery *delivery = context;

    delivery->count++;
    delivery->session = session;
    delivery->size = size;
    assert(size <= sizeof(delivery->payload));
    memcpy(delivery->payload, payload, size);
}

static const struct syncplay_iap2_link_params accessory = {
    1, 4, 4096, 1500, 25, 3, 3, 2,
    { { 10, SYNCPLAY_IAP2_SESSION_CONTROL, 1 },
      { 11, SYNCPLAY_IAP2_SESSION_EXTERNAL_ACCESSORY, 1 } }
};

/* The synthetic device answers with a smaller window and its own timers. */
static const struct syncplay_iap2_link_params device = {
    1, 2, 1024, 100, 20, 2, 2, 2,
    { { 10, SYNCPLAY_IAP2_SESSION_CONTROL, 1 },
      { 11, SYNCPLAY_IAP2_SESSION_EXTERNAL_ACCESSORY, 1 } }
};

static const uint8_t detect[6] = { 0xff, 0x55, 0x02, 0x00, 0xee, 0x10 };

static size_t peer_frame(uint8_t control, uint8_t sequence, uint8_t acknowledgement,
                         uint8_t session, const uint8_t *payload, size_t size,
                         uint8_t *output, size_t capacity)
{
    struct syncplay_iap2_frame frame;

    frame.control = control;
    frame.sequence = sequence;
    frame.acknowledgement = acknowledgement;
    frame.session = session;
    frame.payload = payload;
    frame.payload_size = size;
    return syncplay_iap2_encode_frame(&frame, output, capacity);
}

static void feed(const uint8_t *bytes, size_t size, uint32_t now)
{
    (void)syncplay_iap2_link_receive(&link, bytes, size, now);
}

static void feed_frame(uint8_t control, uint8_t sequence, uint8_t acknowledgement,
                       uint8_t session, const uint8_t *payload, size_t size, uint32_t now)
{
    uint8_t bytes[1100];
    size_t written = peer_frame(control, sequence, acknowledgement, session, payload, size,
                                bytes, sizeof(bytes));

    assert(written != 0);
    feed(bytes, written, now);
}

static uint8_t output[SYNCPLAY_IAP2_LINK_OUTPUT_CAPACITY];
static size_t output_size;
static size_t output_offset;

static void drain(void)
{
    output_size = syncplay_iap2_link_take_output(&link, output, sizeof(output));
    output_offset = 0;
}

/* Decode the next frame the accessory sent. */
static int next_frame(struct syncplay_iap2_frame *frame)
{
    size_t consumed;

    if (output_offset == output_size)
        return 0;
    assert(syncplay_iap2_decode_frame(output + output_offset, output_size - output_offset,
                                      sizeof(output), frame, &consumed) ==
           SYNCPLAY_IAP2_FRAME_COMPLETE);
    output_offset += consumed;
    return 1;
}

static void expect_frame(uint8_t control, uint8_t sequence, uint8_t acknowledgement,
                         struct syncplay_iap2_frame *frame)
{
    assert(next_frame(frame));
    assert(frame->control == control);
    assert(frame->sequence == sequence);
    assert(frame->acknowledgement == acknowledgement);
}

static void expect_silence(void)
{
    drain();
    assert(output_size == 0);
}

/* Bring a link to the connected state with an accessory initial sequence of
 * accessory_sequence and a device initial sequence of device_sequence. */
static void connect_link(uint8_t accessory_sequence, uint8_t device_sequence,
                         struct delivery *delivery)
{
    uint8_t sync[32];
    size_t sync_size = syncplay_iap2_link_params_encode(&device, sync, sizeof(sync));
    struct syncplay_iap2_frame frame;

    memset(delivery, 0, sizeof(*delivery));
    assert(syncplay_iap2_link_init(&link, &accessory, accessory_sequence, deliver, delivery) ==
           SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    drain();
    feed(detect, sizeof(detect), 1);
    drain();
    expect_frame(0x80, accessory_sequence, 0, &frame);
    feed_frame(0xc0, device_sequence, accessory_sequence, 0, sync, sync_size, 2);
    assert(link.state == SYNCPLAY_IAP2_LINK_CONNECTED);
    drain();
    expect_frame(0x40, accessory_sequence, device_sequence, &frame);
    assert(frame.payload_size == 0);
}

static void test_params(void)
{
    uint8_t bytes[32];
    struct syncplay_iap2_link_params decoded, broken;
    size_t size = syncplay_iap2_link_params_encode(&accessory, bytes, sizeof(bytes));

    assert(size == 16);
    assert(bytes[0] == 1 && bytes[1] == 4 && bytes[2] == 0x10 && bytes[3] == 0x00);
    assert(bytes[4] == 0x05 && bytes[5] == 0xdc && bytes[6] == 0 && bytes[7] == 25);
    assert(bytes[8] == 3 && bytes[9] == 3);
    assert(bytes[10] == 10 && bytes[11] == 0 && bytes[13] == 11 && bytes[14] == 2);
    assert(syncplay_iap2_link_params_encode(&accessory, bytes, size - 1) == 0);
    assert(syncplay_iap2_link_params_decode(bytes, size, &decoded) == 0);
    assert(decoded.max_packet_length == 4096 && decoded.retransmit_timeout_ms == 1500 &&
           decoded.session_count == 2 && decoded.sessions[1].type == 2);
    assert(syncplay_iap2_link_params_decode(bytes, size - 1, &decoded) == -1);
    assert(syncplay_iap2_link_params_decode(bytes, 9, &decoded) == -1);

    bytes[0] = 2;
    assert(syncplay_iap2_link_params_decode(bytes, size, &decoded) == -1);
    bytes[0] = 1;
    bytes[1] = 0;
    assert(syncplay_iap2_link_params_decode(bytes, size, &decoded) == -1);
    bytes[1] = 128;
    assert(syncplay_iap2_link_params_decode(bytes, size, &decoded) == -1);
    bytes[1] = 4;
    bytes[2] = 0;
    bytes[3] = 10;
    assert(syncplay_iap2_link_params_decode(bytes, size, &decoded) == -1);
    bytes[2] = 0x10;
    bytes[3] = 0;
    bytes[13] = 10;
    assert(syncplay_iap2_link_params_decode(bytes, size, &decoded) == -1);
    bytes[13] = 11;
    bytes[11] = 2;
    assert(syncplay_iap2_link_params_decode(bytes, size, &decoded) == -1);

    broken = accessory;
    broken.max_packet_length = SYNCPLAY_IAP2_LINK_FRAME_CAPACITY + 1;
    assert(syncplay_iap2_link_init(&link, &broken, 0, NULL, NULL) == SYNCPLAY_IAP2_LINK_ERROR);
}

static void test_detection(void)
{
    struct syncplay_iap2_frame frame;
    uint8_t sync[32];
    size_t i, sync_size = syncplay_iap2_link_params_encode(&device, sync, sizeof(sync));
    uint32_t deadline;
    uint8_t wrong[6] = { 0xff, 0x55, 0x02, 0x00, 0xee, 0x11 };
    uint8_t combined[64];
    size_t combined_size;

    assert(syncplay_iap2_link_init(&link, &accessory, 99, NULL, NULL) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_receive(&link, detect, sizeof(detect), 0) ==
           SYNCPLAY_IAP2_LINK_ERROR);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_ERROR);
    drain();
    assert(output_size == 6 && memcmp(output, detect, 6) == 0);
    assert(syncplay_iap2_link_next_deadline(&link, &deadline) && deadline == 1000);

    /* The echo and the device SYN arrive one byte at a time in one burst. */
    memcpy(combined, detect, sizeof(detect));
    combined_size = sizeof(detect) + peer_frame(0x80, 7, 0, 0, sync, sync_size,
                                                combined + sizeof(detect),
                                                sizeof(combined) - sizeof(detect));
    for (i = 0; i < combined_size; i++)
        feed(combined + i, 1, 5);
    drain();
    expect_frame(0x80, 99, 0, &frame);
    expect_frame(0x40, 99, 7, &frame);
    assert(!next_frame(&frame));
    assert(link.state == SYNCPLAY_IAP2_LINK_NEGOTIATING);

    /* A SYN resend now acknowledges the device SYN. */
    assert(syncplay_iap2_link_tick(&link, 505) == SYNCPLAY_IAP2_LINK_OK);
    drain();
    expect_frame(0xc0, 99, 7, &frame);
    feed_frame(0x40, 7, 99, 0, NULL, 0, 510);
    assert(link.state == SYNCPLAY_IAP2_LINK_CONNECTED);
    assert(link.peer.max_outstanding == 2 && link.peer.max_packet_length == 1024);

    assert(syncplay_iap2_link_init(&link, &accessory, 99, NULL, NULL) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_receive(&link, wrong, sizeof(wrong), 1) == SYNCPLAY_IAP2_LINK_ERROR);
    assert(link.failure == SYNCPLAY_IAP2_LINK_DETECT_MISMATCH);

    assert(syncplay_iap2_link_init(&link, &accessory, 99, NULL, NULL) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    for (i = 1; i < 10; i++)
        assert(syncplay_iap2_link_tick(&link, (uint32_t)(i * 1000)) == SYNCPLAY_IAP2_LINK_OK);
    drain();
    assert(output_size == 60);
    assert(syncplay_iap2_link_tick(&link, 10000) == SYNCPLAY_IAP2_LINK_ERROR);
    assert(link.failure == SYNCPLAY_IAP2_LINK_DETECT_TIMEOUT);

    assert(syncplay_iap2_link_init(&link, &accessory, 99, NULL, NULL) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    feed(detect, sizeof(detect), 0);
    for (i = 1; i < 10; i++)
        assert(syncplay_iap2_link_tick(&link, (uint32_t)(i * 500)) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_tick(&link, 5000) == SYNCPLAY_IAP2_LINK_ERROR);
    assert(link.failure == SYNCPLAY_IAP2_LINK_SYNC_TIMEOUT);

    /* Unacceptable device parameters are reset, not adopted. */
    assert(syncplay_iap2_link_init(&link, &accessory, 99, NULL, NULL) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    feed(detect, sizeof(detect), 0);
    drain();
    sync[0] = 3;
    feed_frame(0xc0, 7, 99, 0, sync, sync_size, 1);
    assert(link.failure == SYNCPLAY_IAP2_LINK_SYNC_REJECTED);
    drain();
    expect_frame(0x10, 99, 0, &frame);
}

static void test_receive(void)
{
    struct delivery delivery;
    struct syncplay_iap2_frame frame;
    static const uint8_t message[] = { 0x40, 0x40, 0x00, 0x06, 0x1d, 0x00 };
    uint8_t garbage[] = { 0x00, 0xff, 0x13, 0xff, 0x5a, 0x00 };
    uint8_t corrupt[32];
    size_t corrupt_size;
    uint32_t deadline;

    connect_link(99, 7, &delivery);

    /* First packet waits for a second one or the cumulative ack timeout. */
    feed_frame(0x40, 8, 99, 10, message, sizeof(message), 10);
    assert(delivery.count == 1 && delivery.session == 10 && delivery.size == sizeof(message));
    assert(memcmp(delivery.payload, message, sizeof(message)) == 0);
    expect_silence();
    assert(syncplay_iap2_link_next_deadline(&link, &deadline) && deadline == 30);
    feed_frame(0x40, 9, 99, 11, message, 2, 12);
    assert(delivery.count == 2 && delivery.session == 11);
    drain();
    expect_frame(0x40, 99, 9, &frame);
    assert(!next_frame(&frame));

    feed_frame(0x40, 10, 99, 10, message, 3, 20);
    assert(syncplay_iap2_link_tick(&link, 39) == SYNCPLAY_IAP2_LINK_OK);
    expect_silence();
    assert(syncplay_iap2_link_tick(&link, 40) == SYNCPLAY_IAP2_LINK_OK);
    drain();
    expect_frame(0x40, 99, 10, &frame);

    /* A duplicate is acknowledged again and not delivered. */
    feed_frame(0x40, 10, 99, 10, message, 3, 41);
    assert(delivery.count == 3);
    drain();
    expect_frame(0x40, 99, 10, &frame);

    /* A gap is reported with the missing sequences and the packet dropped. */
    feed_frame(0x40, 13, 99, 10, message, 3, 42);
    assert(delivery.count == 3);
    drain();
    expect_frame(0x20, 99, 10, &frame);
    assert(frame.payload_size == 2 && frame.payload[0] == 11 && frame.payload[1] == 12);

    /* Noise and a frame with a bad payload checksum are skipped. */
    feed(garbage, sizeof(garbage), 43);
    corrupt_size = peer_frame(0x40, 11, 99, 10, message, 3, corrupt, sizeof(corrupt));
    corrupt[corrupt_size - 1] ^= 0x55;
    feed(corrupt, corrupt_size, 43);
    assert(delivery.count == 3 && link.state == SYNCPLAY_IAP2_LINK_CONNECTED);
    feed_frame(0x40, 11, 99, 10, message, 4, 44);
    assert(delivery.count == 4 && delivery.size == 4);
    assert(link.discarded_bytes > 0);

    /* A repeated device SYN means our ACK was lost; a new one is fatal. */
    {
        uint8_t sync[32];
        size_t sync_size = syncplay_iap2_link_params_encode(&device, sync, sizeof(sync));

        drain();
        feed_frame(0xc0, 7, 99, 0, sync, sync_size, 50);
        assert(link.state == SYNCPLAY_IAP2_LINK_CONNECTED);
        drain();
        expect_frame(0x40, 99, 11, &frame);
        feed_frame(0xc0, 40, 99, 0, sync, sync_size, 51);
        assert(link.failure == SYNCPLAY_IAP2_LINK_UNEXPECTED_SYNC);
    }

    connect_link(99, 7, &delivery);
    feed_frame(0x10, 8, 99, 0, NULL, 0, 3);
    assert(link.failure == SYNCPLAY_IAP2_LINK_PEER_RESET);
}

static void test_send(void)
{
    struct delivery delivery;
    struct syncplay_iap2_frame frame;
    static uint8_t big[1015];
    static const uint8_t payload[] = { 1, 2, 3 };
    uint8_t missing = 1;
    uint32_t deadline;

    connect_link(254, 7, &delivery);
    assert(syncplay_iap2_link_send(&link, 12, payload, sizeof(payload), 10) ==
           SYNCPLAY_IAP2_LINK_ERROR);
    assert(syncplay_iap2_link_send(&link, 10, big, sizeof(big), 10) == SYNCPLAY_IAP2_LINK_ERROR);
    assert(syncplay_iap2_link_send(&link, 10, big, sizeof(big) - 1, 10) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_send(&link, 11, payload, sizeof(payload), 10) ==
           SYNCPLAY_IAP2_LINK_OK);
    /* The device window is two packets. */
    assert(syncplay_iap2_link_send(&link, 10, payload, sizeof(payload), 10) ==
           SYNCPLAY_IAP2_LINK_BUSY);
    drain();
    expect_frame(0x40, 255, 7, &frame);
    assert(frame.session == 10 && frame.payload_size == sizeof(big) - 1);
    expect_frame(0x40, 0, 7, &frame);
    assert(frame.session == 11 && frame.payload_size == 3);
    assert(syncplay_iap2_link_next_deadline(&link, &deadline) && deadline == 110);

    /* Acknowledging the first packet across the wrap reopens one slot. */
    feed_frame(0x40, 7, 255, 0, NULL, 0, 20);
    assert(link.unacked_count == 1);
    assert(syncplay_iap2_link_send(&link, 10, payload, sizeof(payload), 20) ==
           SYNCPLAY_IAP2_LINK_OK);
    drain();
    expect_frame(0x40, 1, 7, &frame);

    /* An extended acknowledgement retransmits the named packet. */
    feed_frame(0x20, 7, 255, 0, &missing, 1, 30);
    drain();
    expect_frame(0x40, 1, 7, &frame);
    assert(!next_frame(&frame));

    /* Packet 0 times out first, then both are resent until the limit. */
    assert(syncplay_iap2_link_tick(&link, 109) == SYNCPLAY_IAP2_LINK_OK);
    expect_silence();
    assert(syncplay_iap2_link_tick(&link, 110) == SYNCPLAY_IAP2_LINK_OK);
    drain();
    expect_frame(0x40, 0, 7, &frame);
    assert(!next_frame(&frame));
    feed_frame(0x40, 7, 1, 0, NULL, 0, 120);
    assert(link.unacked_count == 0);
    assert(!syncplay_iap2_link_next_deadline(&link, &deadline));

    assert(syncplay_iap2_link_send(&link, 10, payload, sizeof(payload), 200) ==
           SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_tick(&link, 300) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_tick(&link, 400) == SYNCPLAY_IAP2_LINK_OK);
    drain();
    expect_frame(0x40, 2, 7, &frame);
    expect_frame(0x40, 2, 7, &frame);
    expect_frame(0x40, 2, 7, &frame);
    assert(syncplay_iap2_link_tick(&link, 500) == SYNCPLAY_IAP2_LINK_ERROR);
    assert(link.failure == SYNCPLAY_IAP2_LINK_RETRANSMIT_LIMIT);
    assert(syncplay_iap2_link_send(&link, 10, payload, sizeof(payload), 500) ==
           SYNCPLAY_IAP2_LINK_ERROR);

    /* A local reset sends RST and stops the link. */
    connect_link(99, 7, &delivery);
    syncplay_iap2_link_reset(&link);
    assert(link.state == SYNCPLAY_IAP2_LINK_FAILED);
    drain();
    expect_frame(0x10, 99, 7, &frame);
}

/* A device may advertise the largest wire frame. That limits our sends only;
 * the payload capacity still bounds what this engine queues. */
static void test_large_peer_packet_length(void)
{
    struct syncplay_iap2_link_params large = device;
    struct syncplay_iap2_frame frame;
    static uint8_t payload[SYNCPLAY_IAP2_LINK_MAX_PAYLOAD + 1];
    uint8_t sync[32];
    size_t sync_size;

    large.max_packet_length = 65535;
    sync_size = syncplay_iap2_link_params_encode(&large, sync, sizeof(sync));
    assert(sync_size != 0);
    assert(syncplay_iap2_link_init(&link, &accessory, 99, NULL, NULL) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    feed(detect, sizeof(detect), 1);
    feed_frame(0xc0, 7, 99, 0, sync, sync_size, 2);
    assert(link.state == SYNCPLAY_IAP2_LINK_CONNECTED && link.peer.max_packet_length == 65535);
    drain();
    assert(syncplay_iap2_link_send(&link, 10, payload, sizeof(payload), 3) ==
           SYNCPLAY_IAP2_LINK_ERROR);
    assert(syncplay_iap2_link_send(&link, 10, payload, sizeof(payload) - 1, 3) ==
           SYNCPLAY_IAP2_LINK_OK);
    drain();
    expect_frame(0x40, 100, 7, &frame);
    assert(frame.payload_size == SYNCPLAY_IAP2_LINK_MAX_PAYLOAD);
}

/* Wired CarKit (DiPlay WIRED_LINK_CONFIG): detect and SYN go out together,
 * the iPhone's echo is skipped, zero-acknowledgement data needs no ACK and
 * never fills the send window, and a repeated SYN+ACK is acknowledged
 * again. */
static void test_wired(void)
{
    static const struct syncplay_iap2_link_params wired = {
        1, 4, 4106, 0, 0, 0, 0, 3,
        { { 10, SYNCPLAY_IAP2_SESSION_CONTROL, 2 },
          { 11, SYNCPLAY_IAP2_SESSION_EXTERNAL_ACCESSORY, 1 },
          { 12, SYNCPLAY_IAP2_SESSION_FILE_TRANSFER, 2 } }
    };
    static const struct syncplay_iap2_link_params iphone = {
        1, 5, 65535, 0, 0, 0, 0, 3,
        { { 10, SYNCPLAY_IAP2_SESSION_CONTROL, 2 },
          { 11, SYNCPLAY_IAP2_SESSION_EXTERNAL_ACCESSORY, 1 },
          { 12, SYNCPLAY_IAP2_SESSION_FILE_TRANSFER, 2 } }
    };
    static const uint8_t control[] = { 0x40, 0x40, 0x00, 0x06, 0xaa, 0x00 };
    struct syncplay_iap2_link_params sent;
    struct syncplay_iap2_frame frame;
    struct delivery delivery;
    uint8_t sync[32];
    size_t sync_size = syncplay_iap2_link_params_encode(&iphone, sync, sizeof(sync));
    unsigned i;

    memset(&delivery, 0, sizeof(delivery));
    assert(syncplay_iap2_link_init(&link, &wired, 99, deliver, &delivery) == SYNCPLAY_IAP2_LINK_OK);
    assert(syncplay_iap2_link_start_wired(&link, 0) == SYNCPLAY_IAP2_LINK_OK);
    assert(link.state == SYNCPLAY_IAP2_LINK_NEGOTIATING);
    drain();
    assert(output_size > sizeof(detect) && memcmp(output, detect, sizeof(detect)) == 0);
    output_offset = sizeof(detect);
    expect_frame(0x80, 99, 0, &frame);
    assert(syncplay_iap2_link_params_decode(frame.payload, frame.payload_size, &sent) == 0);
    assert(sent.max_outstanding == 4 && sent.retransmit_timeout_ms == 0 &&
           sent.cumulative_ack_timeout_ms == 0 && sent.max_retransmissions == 0 &&
           sent.max_cumulative_acks == 0 && sent.session_count == 3 &&
           sent.sessions[0].id == 10 && sent.sessions[0].version == 2);
    assert(output_offset == output_size);

    /* SYN resend while the iPhone is silent. */
    assert(syncplay_iap2_link_tick(&link, 500) == SYNCPLAY_IAP2_LINK_OK);
    drain();
    expect_frame(0x80, 99, 0, &frame);

    /* The iPhone echoes the detect sequence, then answers SYN+ACK. */
    feed(detect, sizeof(detect), 600);
    feed_frame(0xc0, 33, 99, 0, sync, sync_size, 601);
    assert(link.state == SYNCPLAY_IAP2_LINK_CONNECTED);
    drain();
    expect_frame(0x40, 99, 33, &frame);
    assert(frame.payload_size == 0 && output_offset == output_size);

    /* A repeated SYN+ACK (our ACK was lost) is acknowledged again. */
    feed_frame(0xc0, 33, 99, 0, sync, sync_size, 650);
    assert(link.state == SYNCPLAY_IAP2_LINK_CONNECTED);
    drain();
    expect_frame(0x40, 99, 33, &frame);

    /* Control data is delivered and not acknowledged. */
    feed_frame(0x40, 34, 99, 10, control, sizeof(control), 700);
    assert(delivery.count == 1 && delivery.session == 10 && delivery.size == sizeof(control));
    expect_silence();
    assert(syncplay_iap2_link_tick(&link, 5000) == SYNCPLAY_IAP2_LINK_OK);
    expect_silence();

    /* Ten sends with no acknowledgement never report BUSY. */
    for (i = 0; i < 10; i++) {
        assert(syncplay_iap2_link_send(&link, 10, control, sizeof(control), 800 + i) ==
               SYNCPLAY_IAP2_LINK_OK);
        drain();
        expect_frame(0x40, (uint8_t)(100 + i), 34, &frame);
        assert(frame.session == 10 && frame.payload_size == sizeof(control));
    }
    assert(link.unacked_count == 0);
    assert(syncplay_iap2_link_tick(&link, 60000) == SYNCPLAY_IAP2_LINK_OK);
    expect_silence();
    assert(link.state == SYNCPLAY_IAP2_LINK_CONNECTED);
}

int main(void)
{
    test_params();
    test_wired();
    test_large_peer_packet_length();
    test_detection();
    test_receive();
    test_send();
    puts("Synthetic iAP2 link passed detection, negotiation, cumulative and extended acks, "
         "windowing, retransmission, resync, wrap, reset and wired zero-acknowledgement checks.");
    return 0;
}
