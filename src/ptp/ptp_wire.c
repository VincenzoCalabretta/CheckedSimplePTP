#include "ptp_wire.h"

#define PTP_OFF_TYPE 0u
#define PTP_OFF_VERSION 1u
#define PTP_OFF_LENGTH 2u
#define PTP_OFF_DOMAIN 4u
#define PTP_OFF_MINOR_SDO 5u
#define PTP_OFF_FLAGS 6u
#define PTP_OFF_CORRECTION 8u
#define PTP_OFF_RESERVED 16u
#define PTP_OFF_SOURCE 20u
#define PTP_OFF_SEQUENCE 30u
#define PTP_OFF_CONTROL 32u
#define PTP_OFF_LOG_INTERVAL 33u
#define PTP_OFF_BODY 34u

#define PTP_FLAG_TWO_STEP 0x0200u

#define PTP_TYPE_SYNC 0x0u
#define PTP_TYPE_DELAY_REQ 0x1u
#define PTP_TYPE_FOLLOW_UP 0x8u
#define PTP_TYPE_DELAY_RESP 0x9u
#define PTP_TYPE_ANNOUNCE 0xbu

#define PTP_LEN_SYNC 44u
#define PTP_LEN_FOLLOW_UP 44u
#define PTP_LEN_DELAY_REQ 44u
#define PTP_LEN_DELAY_RESP 54u
#define PTP_LEN_ANNOUNCE 54u

#define PTP_CONTROL_SYNC 0x00u
#define PTP_CONTROL_DELAY_REQ 0x01u
#define PTP_CONTROL_FOLLOW_UP 0x02u
#define PTP_CONTROL_DELAY_RESP 0x03u
#define PTP_CONTROL_ANNOUNCE 0x05u

#define PTP_LOG_INTERVAL 0x00u /* 2^0 seconds, used for all profile messages */

static const uint8_t ptp_multicast[6] = { 0x01u, 0x1bu, 0x19u, 0x00u, 0x00u, 0x00u };

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint64_t read_be64(const uint8_t *p)
{
    return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4);
}

static void write_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void write_be64(uint8_t *p, uint64_t v)
{
    write_be32(p, (uint32_t)(v >> 32));
    write_be32(p + 4, (uint32_t)v);
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static int clock_id_is_zero(const struct ptp_clock_id *id)
{
    for (size_t i = 0; i < sizeof(id->bytes); i++) {
        if (id->bytes[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

struct ptp_clock_id ptp_clock_id_from_mac(const uint8_t mac[6])
{
    struct ptp_clock_id id = { { mac[0], mac[1], mac[2], 0xffu, 0xfeu, mac[3], mac[4],
                                 mac[5] } };

    return id;
}

int ptp_clock_id_equal(const struct ptp_clock_id *a, const struct ptp_clock_id *b)
{
    return bytes_equal(a->bytes, b->bytes, sizeof(a->bytes));
}

int ptp_port_id_equal(const struct ptp_port_id *a, const struct ptp_port_id *b)
{
    if (!ptp_clock_id_equal(&a->clock, &b->clock)) {
        return 0;
    }
    return a->port == b->port;
}

static int timestamp_read(const uint8_t *p, struct ptp_timestamp *ts)
{
    ts->seconds = ((uint64_t)read_be16(p) << 32) | (uint64_t)read_be32(p + 2u);
    ts->nanos = read_be32(p + 6u);
    if (ts->nanos >= 1000000000u) {
        return -1;
    }
    return 0;
}

static void timestamp_write(uint8_t *p, const struct ptp_timestamp *ts)
{
    write_be16(p, (uint16_t)(ts->seconds >> 32));
    write_be32(p + 2u, (uint32_t)ts->seconds);
    write_be32(p + 6u, ts->nanos);
}

static int timestamp_valid(const struct ptp_timestamp *ts)
{
    if (ts->seconds >= (1ULL << 48)) {
        return 0;
    }
    return ts->nanos < 1000000000u;
}

static void port_id_read(const uint8_t *p, struct ptp_port_id *id)
{
    for (size_t i = 0; i < 8u; i++) {
        id->clock.bytes[i] = p[i];
    }
    id->port = read_be16(p + 8u);
}

static void port_id_write(uint8_t *p, const struct ptp_port_id *id)
{
    for (size_t i = 0; i < 8u; i++) {
        p[i] = id->clock.bytes[i];
    }
    write_be16(p + 8u, id->port);
}

static int type_supported(uint8_t message_type)
{
    if (message_type == PTP_MSG_SYNC) {
        return 1;
    }
    if (message_type == PTP_MSG_DELAY_REQ) {
        return 1;
    }
    if (message_type == PTP_MSG_FOLLOW_UP) {
        return 1;
    }
    if (message_type == PTP_MSG_DELAY_RESP) {
        return 1;
    }
    if (message_type == PTP_MSG_ANNOUNCE) {
        return 1;
    }
    return 0;
}

static uint8_t type_message_type(uint8_t message_type)
{
    if (message_type == PTP_MSG_SYNC) {
        return PTP_TYPE_SYNC;
    }
    if (message_type == PTP_MSG_FOLLOW_UP) {
        return PTP_TYPE_FOLLOW_UP;
    }
    if (message_type == PTP_MSG_DELAY_REQ) {
        return PTP_TYPE_DELAY_REQ;
    }
    if (message_type == PTP_MSG_DELAY_RESP) {
        return PTP_TYPE_DELAY_RESP;
    }
    return PTP_TYPE_ANNOUNCE;
}

static uint16_t type_message_length(uint8_t message_type)
{
    if (message_type == PTP_MSG_SYNC) {
        return PTP_LEN_SYNC;
    }
    if (message_type == PTP_MSG_FOLLOW_UP) {
        return PTP_LEN_FOLLOW_UP;
    }
    if (message_type == PTP_MSG_DELAY_REQ) {
        return PTP_LEN_DELAY_REQ;
    }
    if (message_type == PTP_MSG_DELAY_RESP) {
        return PTP_LEN_DELAY_RESP;
    }
    return PTP_LEN_ANNOUNCE;
}

static uint8_t type_control(uint8_t message_type)
{
    if (message_type == PTP_MSG_SYNC) {
        return PTP_CONTROL_SYNC;
    }
    if (message_type == PTP_MSG_FOLLOW_UP) {
        return PTP_CONTROL_FOLLOW_UP;
    }
    if (message_type == PTP_MSG_DELAY_REQ) {
        return PTP_CONTROL_DELAY_REQ;
    }
    if (message_type == PTP_MSG_DELAY_RESP) {
        return PTP_CONTROL_DELAY_RESP;
    }
    return PTP_CONTROL_ANNOUNCE;
}

static uint16_t type_flags(uint8_t message_type)
{
    if (message_type == PTP_MSG_SYNC) {
        return PTP_FLAG_TWO_STEP;
    }
    return 0u;
}

int ptp_frame_decode(const uint8_t *frame, size_t frame_len, struct ptp_frame *out)
{
    const uint8_t *ptp;
    const uint8_t *body;
    uint8_t message_type;
    uint16_t message_length;
    uint16_t flags;
    uint16_t expected_flags;
    size_t payload_len;

    if (frame_len < PTP_ETH_HEADER_LEN) {
        return PTP_DECODE_NOT_PTP;
    }
    if (!bytes_equal(frame, ptp_multicast, sizeof(ptp_multicast))) {
        return PTP_DECODE_NOT_PTP;
    }
    if (read_be16(frame + 12u) != PTP_ETHERTYPE) {
        return PTP_DECODE_NOT_PTP;
    }
    if (frame_len < PTP_FRAME_MIN || frame_len > PTP_FRAME_MAX) {
        return PTP_DECODE_INVALID;
    }

    ptp = frame + PTP_ETH_HEADER_LEN;
    payload_len = frame_len - PTP_ETH_HEADER_LEN;
    if (ptp[PTP_OFF_VERSION] != PTP_VERSION) {
        return PTP_DECODE_INVALID;
    }
    if (ptp[PTP_OFF_DOMAIN] != PTP_DOMAIN || ptp[PTP_OFF_MINOR_SDO] != 0u) {
        return PTP_DECODE_INVALID;
    }
    if (ptp[PTP_OFF_TYPE] & 0xf0u) {
        return PTP_DECODE_INVALID;
    }
    message_type = ptp[PTP_OFF_TYPE] & 0x0fu;
    if (!type_supported(message_type)) {
        return PTP_DECODE_INVALID;
    }
    message_length = read_be16(ptp + PTP_OFF_LENGTH);
    if (message_length != type_message_length(message_type)) {
        return PTP_DECODE_INVALID;
    }
    if (payload_len < (size_t)message_length) {
        return PTP_DECODE_INVALID;
    }
    flags = read_be16(ptp + PTP_OFF_FLAGS);
    expected_flags = type_flags(message_type);
    if (flags != expected_flags) {
        return PTP_DECODE_INVALID;
    }
    if (read_be32(ptp + PTP_OFF_RESERVED) != 0u) {
        return PTP_DECODE_INVALID;
    }
    if (ptp[PTP_OFF_CONTROL] != type_control(message_type)) {
        return PTP_DECODE_INVALID;
    }
    if (ptp[PTP_OFF_LOG_INTERVAL] != PTP_LOG_INTERVAL) {
        return PTP_DECODE_INVALID;
    }

    for (size_t i = 0; i < 6u; i++) {
        out->source_mac[i] = frame[6u + i];
    }
    out->message_type = message_type;
    out->sequence_id = read_be16(ptp + PTP_OFF_SEQUENCE);
    port_id_read(ptp + PTP_OFF_SOURCE, &out->source);
    if (out->source.port == 0u || clock_id_is_zero(&out->source.clock)) {
        return PTP_DECODE_INVALID;
    }
    out->correction_fs = (int64_t)read_be64(ptp + PTP_OFF_CORRECTION);

    body = ptp + PTP_OFF_BODY;
    out->requesting = out->source;
    out->timestamp.seconds = 0;
    out->timestamp.nanos = 0;
    out->announce.priority1 = 0;
    out->announce.grandmaster = out->source.clock;
    out->announce.steps_removed = 0;

    if (message_type == PTP_MSG_FOLLOW_UP) {
        if (timestamp_read(body, &out->timestamp) != 0) {
            return PTP_DECODE_INVALID;
        }
    }
    if (message_type == PTP_MSG_DELAY_RESP) {
        if (timestamp_read(body, &out->timestamp) != 0) {
            return PTP_DECODE_INVALID;
        }
        port_id_read(body + 10u, &out->requesting);
        if (out->requesting.port == 0u || clock_id_is_zero(&out->requesting.clock)) {
            return PTP_DECODE_INVALID;
        }
    }
    if (message_type == PTP_MSG_ANNOUNCE) {
        if (read_be16(body) != 0u) { /* currentUtcOffset */
            return PTP_DECODE_INVALID;
        }
        if (body[2] != 0u) { /* reserved */
            return PTP_DECODE_INVALID;
        }
        out->announce.priority1 = body[3];
        if (body[3] < PTP_PRIORITY_MIN || body[3] > PTP_PRIORITY_MAX) {
            return PTP_DECODE_INVALID;
        }
        if (body[4] != PTP_ANNOUNCE_CLOCK_CLASS ||
            body[5] != PTP_ANNOUNCE_CLOCK_ACCURACY ||
            read_be16(body + 6u) != PTP_ANNOUNCE_OFFSET_VARIANCE) {
            return PTP_DECODE_INVALID;
        }
        if (body[8] != PTP_ANNOUNCE_PRIORITY2) {
            return PTP_DECODE_INVALID;
        }
        for (size_t i = 0; i < 8u; i++) {
            out->announce.grandmaster.bytes[i] = body[9u + i];
        }
        if (clock_id_is_zero(&out->announce.grandmaster)) {
            return PTP_DECODE_INVALID;
        }
        out->announce.steps_removed = read_be16(body + 17u);
        if (body[19] != PTP_ANNOUNCE_TIME_SOURCE) {
            return PTP_DECODE_INVALID;
        }
    }
    return PTP_DECODE_OK;
}

int ptp_frame_encode(const struct ptp_frame *frame, uint8_t *out, size_t capacity,
                     size_t *out_len)
{
    uint8_t message_type;
    uint16_t message_length;
    uint16_t flags;
    uint16_t frame_length;
    uint8_t *ptp;
    uint8_t *body;

    if (!type_supported(frame->message_type)) {
        return -1;
    }
    if (clock_id_is_zero(&frame->source.clock) || frame->source.port == 0u) {
        return -1;
    }
    if (frame->message_type == PTP_MSG_FOLLOW_UP || frame->message_type == PTP_MSG_DELAY_RESP) {
        if (!timestamp_valid(&frame->timestamp)) {
            return -1;
        }
    }
    if (frame->message_type == PTP_MSG_DELAY_RESP) {
        if (clock_id_is_zero(&frame->requesting.clock) || frame->requesting.port == 0u) {
            return -1;
        }
    }
    if (frame->message_type == PTP_MSG_ANNOUNCE) {
        if (frame->announce.priority1 < PTP_PRIORITY_MIN ||
            frame->announce.priority1 > PTP_PRIORITY_MAX) {
            return -1;
        }
        if (clock_id_is_zero(&frame->announce.grandmaster)) {
            return -1;
        }
    }
    if (capacity < PTP_FRAME_MIN || capacity < PTP_ETH_HEADER_LEN + PTP_LEN_ANNOUNCE) {
        return -1;
    }

    message_type = type_message_type(frame->message_type);
    message_length = type_message_length(frame->message_type);
    flags = type_flags(frame->message_type);
    frame_length = (uint16_t)(PTP_ETH_HEADER_LEN + message_length);
    if (frame_length < PTP_FRAME_MIN) {
        frame_length = PTP_FRAME_MIN;
    }

    for (size_t i = 0; i < 6u; i++) {
        out[i] = ptp_multicast[i];
    }
    for (size_t i = 0; i < 6u; i++) {
        out[6u + i] = frame->source_mac[i];
    }
    write_be16(out + 12u, PTP_ETHERTYPE);

    ptp = out + PTP_ETH_HEADER_LEN;
    for (size_t i = 0; i < PTP_HEADER_LEN; i++) {
        ptp[i] = 0u;
    }
    ptp[PTP_OFF_TYPE] = message_type;
    ptp[PTP_OFF_VERSION] = PTP_VERSION;
    write_be16(ptp + PTP_OFF_LENGTH, message_length);
    ptp[PTP_OFF_DOMAIN] = PTP_DOMAIN;
    write_be16(ptp + PTP_OFF_FLAGS, flags);
    write_be64(ptp + PTP_OFF_CORRECTION, (uint64_t)frame->correction_fs);
    port_id_write(ptp + PTP_OFF_SOURCE, &frame->source);
    write_be16(ptp + PTP_OFF_SEQUENCE, frame->sequence_id);
    ptp[PTP_OFF_CONTROL] = type_control(frame->message_type);
    ptp[PTP_OFF_LOG_INTERVAL] = PTP_LOG_INTERVAL;

    body = ptp + PTP_OFF_BODY;
    for (size_t i = 0; i < message_length - PTP_HEADER_LEN; i++) {
        body[i] = 0u;
    }
    if (frame->message_type == PTP_MSG_FOLLOW_UP) {
        timestamp_write(body, &frame->timestamp);
    }
    if (frame->message_type == PTP_MSG_DELAY_RESP) {
        timestamp_write(body, &frame->timestamp);
        port_id_write(body + 10u, &frame->requesting);
    }
    if (frame->message_type == PTP_MSG_ANNOUNCE) {
        write_be16(body, 0u); /* currentUtcOffset */
        body[2] = 0u;
        body[3] = frame->announce.priority1;
        body[4] = PTP_ANNOUNCE_CLOCK_CLASS;
        body[5] = PTP_ANNOUNCE_CLOCK_ACCURACY;
        write_be16(body + 6u, PTP_ANNOUNCE_OFFSET_VARIANCE);
        body[8] = PTP_ANNOUNCE_PRIORITY2;
        for (size_t i = 0; i < 8u; i++) {
            body[9u + i] = frame->announce.grandmaster.bytes[i];
        }
        write_be16(body + 17u, frame->announce.steps_removed);
        body[19] = PTP_ANNOUNCE_TIME_SOURCE;
    }

    for (size_t i = PTP_ETH_HEADER_LEN + message_length; i < frame_length; i++) {
        out[i] = 0u;
    }
    *out_len = frame_length;
    return 0;
}
