#include "iap2-link.h"

#include "iap2-link-frame.h"

#include <string.h>

enum {
    CONTROL_SYN = 0x80,
    CONTROL_ACK = 0x40,
    CONTROL_EAK = 0x20,
    CONTROL_RST = 0x10,
    CONTROL_SLP = 0x08,
    PARAMS_FIXED_SIZE = 10,
    FRAME_OVERHEAD = 10,
    DETECT_RESEND_MS = 1000,
    DETECT_ATTEMPTS = 10,
    SYNC_RESEND_MS = 500,
    SYNC_ATTEMPTS = 10
};

static const uint8_t detect_sequence[6] = { 0xff, 0x55, 0x02, 0x00, 0xee, 0x10 };

/* True once now has reached deadline on a wrapping millisecond clock. */
static int reached(uint32_t now, uint32_t deadline)
{
    return (uint32_t)(now - deadline) < 0x80000000u;
}

/* Sequence numbers wrap at 256. With a window of at most 127, a value is at
 * or before limit when the forward distance from it is below 128. */
static int at_or_before(uint8_t sequence, uint8_t limit)
{
    return (uint8_t)(limit - sequence) < 128u;
}

static int params_valid(const struct syncplay_iap2_link_params *params)
{
    size_t i, j;
    int control = 0;

    if (params->version != 1 || params->max_outstanding == 0 ||
        params->max_outstanding > 127 ||
        params->max_packet_length <= FRAME_OVERHEAD ||
        params->session_count == 0 ||
        params->session_count > SYNCPLAY_IAP2_LINK_MAX_SESSIONS)
        return 0;
    for (i = 0; i < params->session_count; i++) {
        if (params->sessions[i].type == SYNCPLAY_IAP2_SESSION_CONTROL)
            control = 1;
        for (j = 0; j < i; j++) {
            if (params->sessions[i].id == params->sessions[j].id)
                return 0;
        }
    }
    return control;
}

size_t syncplay_iap2_link_params_encode(
    const struct syncplay_iap2_link_params *params, uint8_t *output, size_t capacity)
{
    size_t size, i;

    if (params == NULL || output == NULL || !params_valid(params))
        return 0;
    size = PARAMS_FIXED_SIZE + 3 * params->session_count;
    if (size > capacity)
        return 0;
    output[0] = params->version;
    output[1] = params->max_outstanding;
    output[2] = (uint8_t)(params->max_packet_length >> 8);
    output[3] = (uint8_t)params->max_packet_length;
    output[4] = (uint8_t)(params->retransmit_timeout_ms >> 8);
    output[5] = (uint8_t)params->retransmit_timeout_ms;
    output[6] = (uint8_t)(params->cumulative_ack_timeout_ms >> 8);
    output[7] = (uint8_t)params->cumulative_ack_timeout_ms;
    output[8] = params->max_retransmissions;
    output[9] = params->max_cumulative_acks;
    for (i = 0; i < params->session_count; i++) {
        output[PARAMS_FIXED_SIZE + 3 * i] = params->sessions[i].id;
        output[PARAMS_FIXED_SIZE + 3 * i + 1] = params->sessions[i].type;
        output[PARAMS_FIXED_SIZE + 3 * i + 2] = params->sessions[i].version;
    }
    return size;
}

int syncplay_iap2_link_params_decode(
    const uint8_t *bytes, size_t size, struct syncplay_iap2_link_params *params)
{
    struct syncplay_iap2_link_params decoded;
    size_t i;

    if (bytes == NULL || params == NULL || size < PARAMS_FIXED_SIZE ||
        (size - PARAMS_FIXED_SIZE) % 3 != 0 ||
        (size - PARAMS_FIXED_SIZE) / 3 > SYNCPLAY_IAP2_LINK_MAX_SESSIONS)
        return -1;
    memset(&decoded, 0, sizeof(decoded));
    decoded.version = bytes[0];
    decoded.max_outstanding = bytes[1];
    decoded.max_packet_length = (uint16_t)((bytes[2] << 8) | bytes[3]);
    decoded.retransmit_timeout_ms = (uint16_t)((bytes[4] << 8) | bytes[5]);
    decoded.cumulative_ack_timeout_ms = (uint16_t)((bytes[6] << 8) | bytes[7]);
    decoded.max_retransmissions = bytes[8];
    decoded.max_cumulative_acks = bytes[9];
    decoded.session_count = (size - PARAMS_FIXED_SIZE) / 3;
    for (i = 0; i < decoded.session_count; i++) {
        decoded.sessions[i].id = bytes[PARAMS_FIXED_SIZE + 3 * i];
        decoded.sessions[i].type = bytes[PARAMS_FIXED_SIZE + 3 * i + 1];
        decoded.sessions[i].version = bytes[PARAMS_FIXED_SIZE + 3 * i + 2];
    }
    if (!params_valid(&decoded))
        return -1;
    *params = decoded;
    return 0;
}

static void fail(struct syncplay_iap2_link *link, enum syncplay_iap2_link_failure failure)
{
    if (link->state != SYNCPLAY_IAP2_LINK_FAILED) {
        link->state = SYNCPLAY_IAP2_LINK_FAILED;
        link->failure = failure;
    }
}

static void append(struct syncplay_iap2_link *link, const uint8_t *bytes, size_t size)
{
    if (link->state == SYNCPLAY_IAP2_LINK_FAILED &&
        link->failure == SYNCPLAY_IAP2_LINK_OUTPUT_OVERFLOW)
        return;
    if (size > sizeof(link->output) - link->output_size) {
        fail(link, SYNCPLAY_IAP2_LINK_OUTPUT_OVERFLOW);
        return;
    }
    memcpy(link->output + link->output_size, bytes, size);
    link->output_size += size;
}

static void write_frame(struct syncplay_iap2_link *link, uint8_t control,
                        uint8_t sequence, uint8_t session,
                        const uint8_t *payload, size_t payload_size)
{
    uint8_t frame[SYNCPLAY_IAP2_LINK_FRAME_CAPACITY];
    struct syncplay_iap2_frame header;
    size_t size;

    header.control = control;
    header.sequence = sequence;
    header.acknowledgement = link->receive_sequence;
    header.session = session;
    header.payload = payload;
    header.payload_size = payload_size;
    size = syncplay_iap2_encode_frame(&header, frame, sizeof(frame));
    if (size == 0) {
        fail(link, SYNCPLAY_IAP2_LINK_OUTPUT_OVERFLOW);
        return;
    }
    append(link, frame, size);
}

static void send_sync(struct syncplay_iap2_link *link)
{
    uint8_t payload[PARAMS_FIXED_SIZE + 3 * SYNCPLAY_IAP2_LINK_MAX_SESSIONS];
    size_t size = syncplay_iap2_link_params_encode(&link->local, payload, sizeof(payload));
    uint8_t control = CONTROL_SYN;

    if (link->peer_synchronized)
        control |= CONTROL_ACK;
    write_frame(link, control, link->sync_sequence, 0, payload, size);
}

/* An acknowledgement carries the last data or SYN sequence sent and the last
 * in-order sequence received. Sending one clears the delayed-ack state. */
static void send_ack(struct syncplay_iap2_link *link)
{
    write_frame(link, CONTROL_ACK, link->send_sequence, 0, NULL, 0);
    link->pending_acks = 0;
    link->ack_timer_armed = 0;
}

static struct syncplay_iap2_link_packet *unacked_at(struct syncplay_iap2_link *link, size_t index)
{
    return &link->unacked[(link->unacked_first + index) % SYNCPLAY_IAP2_LINK_SEND_WINDOW];
}

static size_t send_window(const struct syncplay_iap2_link *link)
{
    return link->peer.max_outstanding < SYNCPLAY_IAP2_LINK_SEND_WINDOW
               ? link->peer.max_outstanding
               : SYNCPLAY_IAP2_LINK_SEND_WINDOW;
}

static void transmit(struct syncplay_iap2_link *link, struct syncplay_iap2_link_packet *packet,
                     uint32_t now)
{
    write_frame(link, CONTROL_ACK, packet->sequence, packet->session,
                packet->payload, packet->payload_size);
    packet->deadline_ms = now + link->peer.retransmit_timeout_ms;
    /* The data frame piggybacks the current acknowledgement. */
    link->pending_acks = 0;
    link->ack_timer_armed = 0;
}

static void retransmit(struct syncplay_iap2_link *link, struct syncplay_iap2_link_packet *packet,
                       uint32_t now)
{
    if (packet->retransmissions >= link->peer.max_retransmissions) {
        fail(link, SYNCPLAY_IAP2_LINK_RETRANSMIT_LIMIT);
        return;
    }
    packet->retransmissions++;
    transmit(link, packet, now);
}

static void connect_if_acknowledged(struct syncplay_iap2_link *link, uint8_t acknowledgement)
{
    if (link->state == SYNCPLAY_IAP2_LINK_NEGOTIATING && link->peer_synchronized &&
        acknowledgement == link->sync_sequence) {
        link->state = SYNCPLAY_IAP2_LINK_CONNECTED;
        link->attempts = 0;
    }
}

static void release_acknowledged(struct syncplay_iap2_link *link, uint8_t acknowledgement)
{
    while (link->unacked_count > 0 &&
           at_or_before(unacked_at(link, 0)->sequence, acknowledgement)) {
        link->unacked_first = (link->unacked_first + 1) % SYNCPLAY_IAP2_LINK_SEND_WINDOW;
        link->unacked_count--;
    }
}

static int params_equal(const struct syncplay_iap2_link_params *a,
                        const struct syncplay_iap2_link_params *b)
{
    size_t i;

    if (a->version != b->version || a->max_outstanding != b->max_outstanding ||
        a->max_packet_length != b->max_packet_length ||
        a->retransmit_timeout_ms != b->retransmit_timeout_ms ||
        a->cumulative_ack_timeout_ms != b->cumulative_ack_timeout_ms ||
        a->max_retransmissions != b->max_retransmissions ||
        a->max_cumulative_acks != b->max_cumulative_acks ||
        a->session_count != b->session_count)
        return 0;
    for (i = 0; i < a->session_count; i++) {
        if (a->sessions[i].id != b->sessions[i].id ||
            a->sessions[i].type != b->sessions[i].type ||
            a->sessions[i].version != b->sessions[i].version)
            return 0;
    }
    return 1;
}

static void handle_sync(struct syncplay_iap2_link *link, const struct syncplay_iap2_frame *frame)
{
    struct syncplay_iap2_link_params params;

    if (link->state == SYNCPLAY_IAP2_LINK_CONNECTED) {
        /* A repeated SYN from the same negotiation means our ACK was lost. */
        if (frame->sequence == link->peer_sync_sequence &&
            syncplay_iap2_link_params_decode(frame->payload, frame->payload_size, &params) == 0 &&
            params_equal(&params, &link->peer)) {
            send_ack(link);
            return;
        }
        fail(link, SYNCPLAY_IAP2_LINK_UNEXPECTED_SYNC);
        return;
    }
    if (link->state != SYNCPLAY_IAP2_LINK_NEGOTIATING)
        return;
    /* The peer's packet length bounds what we send, not what we receive, so
     * any valid value is accepted; sends are clamped to the local payload
     * capacity as well. */
    memset(&params, 0, sizeof(params));
    if (syncplay_iap2_link_params_decode(frame->payload, frame->payload_size, &params) != 0) {
        write_frame(link, CONTROL_RST, link->sync_sequence, 0, NULL, 0);
        fail(link, SYNCPLAY_IAP2_LINK_SYNC_REJECTED);
        return;
    }
    link->peer = params;
    link->peer_synchronized = 1;
    link->peer_sync_sequence = frame->sequence;
    link->receive_sequence = frame->sequence;
    send_ack(link);
}

static void handle_extended_ack(struct syncplay_iap2_link *link,
                                const struct syncplay_iap2_frame *frame, uint32_t now)
{
    size_t i, j;

    if (link->state != SYNCPLAY_IAP2_LINK_CONNECTED)
        return;
    for (i = 0; i < link->unacked_count && link->state == SYNCPLAY_IAP2_LINK_CONNECTED; i++) {
        struct syncplay_iap2_link_packet *packet = unacked_at(link, i);

        for (j = 0; j < frame->payload_size; j++) {
            if (frame->payload[j] == packet->sequence) {
                retransmit(link, packet, now);
                break;
            }
        }
    }
}

static void handle_data(struct syncplay_iap2_link *link, const struct syncplay_iap2_frame *frame,
                        uint32_t now)
{
    uint8_t expected = (uint8_t)(link->receive_sequence + 1);
    uint8_t missing[127];
    size_t count = 0;
    uint8_t sequence;

    if (link->state != SYNCPLAY_IAP2_LINK_CONNECTED)
        return;
    if (frame->sequence != expected) {
        link->dropped_packets++;
        if (at_or_before(frame->sequence, link->receive_sequence)) {
            /* Duplicate: our acknowledgement was probably lost. */
            send_ack(link);
            return;
        }
        for (sequence = expected; sequence != frame->sequence && count < sizeof(missing);
             sequence++)
            missing[count++] = sequence;
        write_frame(link, CONTROL_EAK, link->send_sequence, 0, missing, count);
        link->pending_acks = 0;
        link->ack_timer_armed = 0;
        return;
    }
    link->receive_sequence = frame->sequence;
    if (link->deliver != NULL)
        link->deliver(link->deliver_context, frame->session, frame->payload, frame->payload_size);
    if (link->state != SYNCPLAY_IAP2_LINK_CONNECTED)
        return;
    /* A peer that allows zero cumulative acknowledgements (the wired CarKit
     * link) expects none for data; later frames still carry the current
     * acknowledgement number. DiPlay's Iap2LinkEngine does the same. */
    if (link->peer.max_cumulative_acks == 0)
        return;
    link->pending_acks++;
    if (link->peer.cumulative_ack_timeout_ms == 0 ||
        link->pending_acks >= link->peer.max_cumulative_acks) {
        send_ack(link);
    } else if (!link->ack_timer_armed) {
        link->ack_timer_armed = 1;
        link->ack_deadline_ms = now + link->peer.cumulative_ack_timeout_ms;
    }
}

static void handle_frame(struct syncplay_iap2_link *link, const struct syncplay_iap2_frame *frame,
                         uint32_t now)
{
    if (frame->control & CONTROL_RST) {
        fail(link, SYNCPLAY_IAP2_LINK_PEER_RESET);
        return;
    }
    if (frame->control & CONTROL_SYN) {
        handle_sync(link, frame);
        if (link->state == SYNCPLAY_IAP2_LINK_NEGOTIATING && (frame->control & CONTROL_ACK))
            connect_if_acknowledged(link, frame->acknowledgement);
        return;
    }
    if (frame->control & CONTROL_ACK) {
        connect_if_acknowledged(link, frame->acknowledgement);
        if (link->state == SYNCPLAY_IAP2_LINK_CONNECTED)
            release_acknowledged(link, frame->acknowledgement);
    }
    if (frame->control & CONTROL_EAK) {
        handle_extended_ack(link, frame, now);
        return;
    }
    if ((frame->control & ~(CONTROL_ACK | CONTROL_SLP)) == 0 && frame->payload_size != 0)
        handle_data(link, frame, now);
}

static void consume_input(struct syncplay_iap2_link *link, size_t size)
{
    memmove(link->input, link->input + size, link->input_size - size);
    link->input_size -= size;
}

/* Process complete frames in the input buffer. Corrupt headers and payloads
 * are skipped by scanning for the next start-of-frame marker. */
static void parse_input(struct syncplay_iap2_link *link, uint32_t now)
{
    while (link->state != SYNCPLAY_IAP2_LINK_FAILED) {
        struct syncplay_iap2_frame frame;
        size_t consumed = 0;
        enum syncplay_iap2_frame_status status;

        if (link->state == SYNCPLAY_IAP2_LINK_DETECTING) {
            size_t compare = link->input_size < sizeof(detect_sequence)
                                 ? link->input_size : sizeof(detect_sequence);

            if (memcmp(link->input, detect_sequence, compare) != 0) {
                fail(link, SYNCPLAY_IAP2_LINK_DETECT_MISMATCH);
                return;
            }
            if (compare < sizeof(detect_sequence))
                return;
            consume_input(link, sizeof(detect_sequence));
            link->state = SYNCPLAY_IAP2_LINK_NEGOTIATING;
            link->attempts = 1;
            link->attempt_deadline_ms = now + SYNC_RESEND_MS;
            send_sync(link);
            continue;
        }
        if (link->input_size == 0)
            return;
        if (link->input[0] != 0xff || (link->input_size > 1 && link->input[1] != 0x5a)) {
            consume_input(link, 1);
            link->discarded_bytes++;
            continue;
        }
        status = syncplay_iap2_decode_frame(link->input, link->input_size,
                                            sizeof(link->input), &frame, &consumed);
        if (status == SYNCPLAY_IAP2_FRAME_INCOMPLETE)
            return;
        if (status == SYNCPLAY_IAP2_FRAME_INVALID) {
            consume_input(link, 1);
            link->discarded_bytes++;
            continue;
        }
        handle_frame(link, &frame, now);
        consume_input(link, consumed);
    }
}

int syncplay_iap2_link_init(struct syncplay_iap2_link *link,
                            const struct syncplay_iap2_link_params *local,
                            uint8_t initial_sequence,
                            syncplay_iap2_link_deliver deliver, void *context)
{
    if (link == NULL || local == NULL || !params_valid(local) ||
        local->max_packet_length > SYNCPLAY_IAP2_LINK_FRAME_CAPACITY)
        return SYNCPLAY_IAP2_LINK_ERROR;
    memset(link, 0, sizeof(*link));
    link->state = SYNCPLAY_IAP2_LINK_IDLE;
    link->local = *local;
    link->sync_sequence = initial_sequence;
    link->send_sequence = initial_sequence;
    link->deliver = deliver;
    link->deliver_context = context;
    return SYNCPLAY_IAP2_LINK_OK;
}

int syncplay_iap2_link_start(struct syncplay_iap2_link *link, uint32_t now_ms)
{
    if (link == NULL || link->state != SYNCPLAY_IAP2_LINK_IDLE)
        return SYNCPLAY_IAP2_LINK_ERROR;
    link->state = SYNCPLAY_IAP2_LINK_DETECTING;
    link->attempts = 1;
    link->attempt_deadline_ms = now_ms + DETECT_RESEND_MS;
    append(link, detect_sequence, sizeof(detect_sequence));
    return link->state == SYNCPLAY_IAP2_LINK_FAILED ? SYNCPLAY_IAP2_LINK_ERROR
                                                   : SYNCPLAY_IAP2_LINK_OK;
}

/* Wired CarKit (DiPlay Iap2LinkChannel.open, wiredInitiator): send the detect
 * sequence and the SYN at once, without waiting for the echo. The echo, if
 * the iPhone sends one, is skipped while scanning for frames. */
int syncplay_iap2_link_start_wired(struct syncplay_iap2_link *link, uint32_t now_ms)
{
    if (link == NULL || link->state != SYNCPLAY_IAP2_LINK_IDLE)
        return SYNCPLAY_IAP2_LINK_ERROR;
    append(link, detect_sequence, sizeof(detect_sequence));
    link->state = SYNCPLAY_IAP2_LINK_NEGOTIATING;
    link->attempts = 1;
    link->attempt_deadline_ms = now_ms + SYNC_RESEND_MS;
    send_sync(link);
    return link->state == SYNCPLAY_IAP2_LINK_FAILED ? SYNCPLAY_IAP2_LINK_ERROR
                                                   : SYNCPLAY_IAP2_LINK_OK;
}

int syncplay_iap2_link_receive(struct syncplay_iap2_link *link,
                               const uint8_t *bytes, size_t size, uint32_t now_ms)
{
    if (link == NULL || (bytes == NULL && size != 0) || link->state == SYNCPLAY_IAP2_LINK_IDLE)
        return SYNCPLAY_IAP2_LINK_ERROR;
    while (size > 0 && link->state != SYNCPLAY_IAP2_LINK_FAILED) {
        size_t room = sizeof(link->input) - link->input_size;
        size_t chunk = size < room ? size : room;

        memcpy(link->input + link->input_size, bytes, chunk);
        link->input_size += chunk;
        bytes += chunk;
        size -= chunk;
        parse_input(link, now_ms);
    }
    return link->state == SYNCPLAY_IAP2_LINK_FAILED ? SYNCPLAY_IAP2_LINK_ERROR
                                                   : SYNCPLAY_IAP2_LINK_OK;
}

static int peer_declares(const struct syncplay_iap2_link *link, uint8_t session)
{
    size_t i;

    for (i = 0; i < link->peer.session_count; i++) {
        if (link->peer.sessions[i].id == session)
            return 1;
    }
    return 0;
}

int syncplay_iap2_link_send(struct syncplay_iap2_link *link, uint8_t session,
                            const uint8_t *payload, size_t size, uint32_t now_ms)
{
    struct syncplay_iap2_link_packet *packet;

    if (link == NULL || link->state != SYNCPLAY_IAP2_LINK_CONNECTED || payload == NULL ||
        size == 0 || size > SYNCPLAY_IAP2_LINK_MAX_PAYLOAD ||
        size > (size_t)link->peer.max_packet_length - FRAME_OVERHEAD ||
        !peer_declares(link, session))
        return SYNCPLAY_IAP2_LINK_ERROR;
    if (link->unacked_count >= send_window(link))
        return SYNCPLAY_IAP2_LINK_BUSY;
    link->send_sequence++;
    packet = unacked_at(link, link->unacked_count);
    /* Without retransmissions (the wired zero-acknowledgement link) nothing
     * waits for an acknowledgement, so the window never fills. */
    if (link->peer.max_retransmissions > 0)
        link->unacked_count++;
    packet->sequence = link->send_sequence;
    packet->session = session;
    packet->retransmissions = 0;
    packet->payload_size = size;
    memcpy(packet->payload, payload, size);
    transmit(link, packet, now_ms);
    return link->state == SYNCPLAY_IAP2_LINK_FAILED ? SYNCPLAY_IAP2_LINK_ERROR
                                                   : SYNCPLAY_IAP2_LINK_OK;
}

int syncplay_iap2_link_tick(struct syncplay_iap2_link *link, uint32_t now_ms)
{
    size_t i;

    if (link == NULL)
        return SYNCPLAY_IAP2_LINK_ERROR;
    switch (link->state) {
    case SYNCPLAY_IAP2_LINK_DETECTING:
        if (reached(now_ms, link->attempt_deadline_ms)) {
            if (link->attempts >= DETECT_ATTEMPTS) {
                fail(link, SYNCPLAY_IAP2_LINK_DETECT_TIMEOUT);
                break;
            }
            link->attempts++;
            link->attempt_deadline_ms = now_ms + DETECT_RESEND_MS;
            append(link, detect_sequence, sizeof(detect_sequence));
        }
        break;
    case SYNCPLAY_IAP2_LINK_NEGOTIATING:
        if (reached(now_ms, link->attempt_deadline_ms)) {
            if (link->attempts >= SYNC_ATTEMPTS) {
                fail(link, SYNCPLAY_IAP2_LINK_SYNC_TIMEOUT);
                break;
            }
            link->attempts++;
            link->attempt_deadline_ms = now_ms + SYNC_RESEND_MS;
            send_sync(link);
        }
        break;
    case SYNCPLAY_IAP2_LINK_CONNECTED:
        if (link->ack_timer_armed && reached(now_ms, link->ack_deadline_ms))
            send_ack(link);
        for (i = 0; i < link->unacked_count && link->state == SYNCPLAY_IAP2_LINK_CONNECTED; i++) {
            struct syncplay_iap2_link_packet *packet = unacked_at(link, i);

            if (link->peer.max_retransmissions > 0 && reached(now_ms, packet->deadline_ms))
                retransmit(link, packet, now_ms);
        }
        break;
    default:
        break;
    }
    return link->state == SYNCPLAY_IAP2_LINK_FAILED ? SYNCPLAY_IAP2_LINK_ERROR
                                                   : SYNCPLAY_IAP2_LINK_OK;
}

int syncplay_iap2_link_next_deadline(const struct syncplay_iap2_link *link,
                                     uint32_t *deadline_ms)
{
    int found = 0;
    uint32_t earliest = 0;
    size_t i;

    if (link == NULL || deadline_ms == NULL)
        return 0;
    if (link->state == SYNCPLAY_IAP2_LINK_DETECTING ||
        link->state == SYNCPLAY_IAP2_LINK_NEGOTIATING) {
        *deadline_ms = link->attempt_deadline_ms;
        return 1;
    }
    if (link->state != SYNCPLAY_IAP2_LINK_CONNECTED)
        return 0;
    if (link->ack_timer_armed) {
        earliest = link->ack_deadline_ms;
        found = 1;
    }
    if (link->peer.max_retransmissions > 0) {
        for (i = 0; i < link->unacked_count; i++) {
            uint32_t deadline = link->unacked[(link->unacked_first + i) %
                                              SYNCPLAY_IAP2_LINK_SEND_WINDOW].deadline_ms;

            if (!found || reached(earliest, deadline)) {
                earliest = deadline;
                found = 1;
            }
        }
    }
    if (found)
        *deadline_ms = earliest;
    return found;
}

size_t syncplay_iap2_link_take_output(struct syncplay_iap2_link *link,
                                      uint8_t *output, size_t capacity)
{
    size_t size;

    if (link == NULL || output == NULL)
        return 0;
    size = link->output_size < capacity ? link->output_size : capacity;
    memcpy(output, link->output, size);
    memmove(link->output, link->output + size, link->output_size - size);
    link->output_size -= size;
    return size;
}

void syncplay_iap2_link_reset(struct syncplay_iap2_link *link)
{
    if (link == NULL || link->state == SYNCPLAY_IAP2_LINK_IDLE ||
        link->state == SYNCPLAY_IAP2_LINK_FAILED)
        return;
    write_frame(link, CONTROL_RST, link->send_sequence, 0, NULL, 0);
    fail(link, SYNCPLAY_IAP2_LINK_NO_FAILURE);
}
