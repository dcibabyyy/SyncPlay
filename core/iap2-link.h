#ifndef SYNCPLAY_IAP2_LINK_H
#define SYNCPLAY_IAP2_LINK_H

/* Accessory-side iAP2 link layer over an established reliable byte stream,
 * such as a Bluetooth RFCOMM channel once one is available on the target.
 *
 * The engine is transport-neutral and allocation-free. The caller feeds
 * received bytes, advances time with a monotonic millisecond clock, drains the
 * bytes to transmit, and receives in-order session payloads through a
 * callback. It covers detection, link synchronization, sequencing,
 * cumulative and extended acknowledgement, retransmission and reset. It does
 * not implement the control session messages that run above it.
 *
 * Out-of-order data is dropped and reported to the peer with an extended
 * acknowledgement, so receive memory does not grow with the peer's window. */

#include <stddef.h>
#include <stdint.h>

#ifndef SYNCPLAY_IAP2_LINK_MAX_PAYLOAD
#define SYNCPLAY_IAP2_LINK_MAX_PAYLOAD 4096
#endif
#ifndef SYNCPLAY_IAP2_LINK_SEND_WINDOW
#define SYNCPLAY_IAP2_LINK_SEND_WINDOW 8
#endif

enum {
    SYNCPLAY_IAP2_LINK_MAX_SESSIONS = 4,
    SYNCPLAY_IAP2_LINK_FRAME_CAPACITY = SYNCPLAY_IAP2_LINK_MAX_PAYLOAD + 10,
    SYNCPLAY_IAP2_LINK_OUTPUT_CAPACITY =
        (SYNCPLAY_IAP2_LINK_SEND_WINDOW + 4) * SYNCPLAY_IAP2_LINK_FRAME_CAPACITY
};

enum syncplay_iap2_session_type {
    SYNCPLAY_IAP2_SESSION_CONTROL = 0,
    SYNCPLAY_IAP2_SESSION_FILE_TRANSFER = 1,
    SYNCPLAY_IAP2_SESSION_EXTERNAL_ACCESSORY = 2
};

struct syncplay_iap2_session_info {
    uint8_t id;
    uint8_t type;
    uint8_t version;
};

/* Link synchronization parameters carried in a SYN payload. */
struct syncplay_iap2_link_params {
    uint8_t version;
    uint8_t max_outstanding;
    uint16_t max_packet_length;
    uint16_t retransmit_timeout_ms;
    uint16_t cumulative_ack_timeout_ms;
    uint8_t max_retransmissions;
    uint8_t max_cumulative_acks;
    size_t session_count;
    struct syncplay_iap2_session_info sessions[SYNCPLAY_IAP2_LINK_MAX_SESSIONS];
};

/* Encode or decode a SYN payload. Both reject parameter sets that this
 * engine cannot honor: link version other than 1, a window of zero or above
 * 127, a packet length that cannot carry a payload, more sessions than
 * SYNCPLAY_IAP2_LINK_MAX_SESSIONS, duplicate session identifiers or no
 * control session. encode returns the size, or zero on error. */
size_t syncplay_iap2_link_params_encode(
    const struct syncplay_iap2_link_params *params, uint8_t *output, size_t capacity);
int syncplay_iap2_link_params_decode(
    const uint8_t *bytes, size_t size, struct syncplay_iap2_link_params *params);

enum syncplay_iap2_link_state {
    SYNCPLAY_IAP2_LINK_IDLE,
    SYNCPLAY_IAP2_LINK_DETECTING,
    SYNCPLAY_IAP2_LINK_NEGOTIATING,
    SYNCPLAY_IAP2_LINK_CONNECTED,
    SYNCPLAY_IAP2_LINK_FAILED
};

enum syncplay_iap2_link_failure {
    SYNCPLAY_IAP2_LINK_NO_FAILURE,
    SYNCPLAY_IAP2_LINK_DETECT_MISMATCH,
    SYNCPLAY_IAP2_LINK_DETECT_TIMEOUT,
    SYNCPLAY_IAP2_LINK_SYNC_TIMEOUT,
    SYNCPLAY_IAP2_LINK_SYNC_REJECTED,
    SYNCPLAY_IAP2_LINK_UNEXPECTED_SYNC,
    SYNCPLAY_IAP2_LINK_PEER_RESET,
    SYNCPLAY_IAP2_LINK_RETRANSMIT_LIMIT,
    SYNCPLAY_IAP2_LINK_OUTPUT_OVERFLOW
};

enum syncplay_iap2_link_result {
    SYNCPLAY_IAP2_LINK_OK = 0,
    SYNCPLAY_IAP2_LINK_BUSY = 1,
    SYNCPLAY_IAP2_LINK_ERROR = -1
};

/* Called once per in-order data packet. The payload is valid only during the
 * call. The callback must not call back into the same link. */
typedef void (*syncplay_iap2_link_deliver)(
    void *context, uint8_t session, const uint8_t *payload, size_t payload_size);

struct syncplay_iap2_link_packet {
    uint8_t sequence;
    uint8_t session;
    uint8_t retransmissions;
    uint32_t deadline_ms;
    size_t payload_size;
    uint8_t payload[SYNCPLAY_IAP2_LINK_MAX_PAYLOAD];
};

/* Treat the members as private. The struct is public so callers can place it
 * statically; it is large, so avoid putting it on a small stack. */
struct syncplay_iap2_link {
    enum syncplay_iap2_link_state state;
    enum syncplay_iap2_link_failure failure;
    struct syncplay_iap2_link_params local;
    struct syncplay_iap2_link_params peer;
    syncplay_iap2_link_deliver deliver;
    void *deliver_context;

    uint8_t sync_sequence;
    uint8_t send_sequence;
    uint8_t peer_sync_sequence;
    uint8_t receive_sequence;
    int peer_synchronized;

    unsigned attempts;
    uint32_t attempt_deadline_ms;

    unsigned pending_acks;
    int ack_timer_armed;
    uint32_t ack_deadline_ms;

    size_t unacked_count;
    size_t unacked_first;
    struct syncplay_iap2_link_packet unacked[SYNCPLAY_IAP2_LINK_SEND_WINDOW];

    size_t input_size;
    uint8_t input[SYNCPLAY_IAP2_LINK_FRAME_CAPACITY];
    size_t output_size;
    uint8_t output[SYNCPLAY_IAP2_LINK_OUTPUT_CAPACITY];

    unsigned long discarded_bytes;
    unsigned long dropped_packets;
};

/* Prepare an idle link. local must pass params validation and advertise a
 * packet length within SYNCPLAY_IAP2_LINK_FRAME_CAPACITY. */
int syncplay_iap2_link_init(struct syncplay_iap2_link *link,
                            const struct syncplay_iap2_link_params *local,
                            uint8_t initial_sequence,
                            syncplay_iap2_link_deliver deliver, void *context);

/* Queue the iAP2 detect sequence and wait for the peer to echo it. */
int syncplay_iap2_link_start(struct syncplay_iap2_link *link, uint32_t now_ms);

/* Wired CarKit link: queue the detect sequence and the SYN together, as the
 * accessory initiates on the iPhone's com.apple.carkit.service stream.
 * Pair it with local parameters of zero retransmissions and zero
 * cumulative acknowledgements (DiPlay's WIRED_LINK_CONFIG): a peer that
 * advertises zero retransmissions gets no retransmission queue, and a peer
 * that advertises zero cumulative acknowledgements gets no data ACKs. */
int syncplay_iap2_link_start_wired(struct syncplay_iap2_link *link, uint32_t now_ms);

/* Feed received bytes in any split. Returns an error once the link fails. */
int syncplay_iap2_link_receive(struct syncplay_iap2_link *link,
                               const uint8_t *bytes, size_t size, uint32_t now_ms);

/* Queue one data packet. BUSY means the peer's window is full; retry after
 * more acknowledgements arrive. ERROR covers a link that is not connected, a
 * session the peer did not declare and an oversized payload. */
int syncplay_iap2_link_send(struct syncplay_iap2_link *link, uint8_t session,
                            const uint8_t *payload, size_t size, uint32_t now_ms);

/* Run timers: detect and SYN resend, delayed acknowledgement and
 * retransmission. Call it at least by syncplay_iap2_link_next_deadline. */
int syncplay_iap2_link_tick(struct syncplay_iap2_link *link, uint32_t now_ms);

/* Returns nonzero and sets *deadline_ms when a timer is pending. */
int syncplay_iap2_link_next_deadline(const struct syncplay_iap2_link *link,
                                     uint32_t *deadline_ms);

/* Move up to capacity pending transmit bytes to output. Returns the count. */
size_t syncplay_iap2_link_take_output(struct syncplay_iap2_link *link,
                                      uint8_t *output, size_t capacity);

/* Send a reset and enter the failed state. */
void syncplay_iap2_link_reset(struct syncplay_iap2_link *link);

#endif
