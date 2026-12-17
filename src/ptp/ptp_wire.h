#ifndef SAFE_PTP_PTP_WIRE_H
#define SAFE_PTP_PTP_WIRE_H

#include <stddef.h>
#include <stdint.h>

#define PTP_ETHERTYPE 0x88f7u
#define PTP_ETH_HEADER_LEN 14u
#define PTP_HEADER_LEN 34u
#define PTP_FRAME_MIN 60u
#define PTP_FRAME_MAX 1514u

#define PTP_DOMAIN 0u
#define PTP_VERSION 2u

/* Fixed profile constants carried in Announce messages. */
#define PTP_ANNOUNCE_CLOCK_CLASS 248u
#define PTP_ANNOUNCE_CLOCK_ACCURACY 0xfeu
#define PTP_ANNOUNCE_OFFSET_VARIANCE 0xffffu
#define PTP_ANNOUNCE_PRIORITY2 128u
#define PTP_ANNOUNCE_TIME_SOURCE 0xa0u

#define PTP_PRIORITY_MIN 1u
#define PTP_PRIORITY_MAX 254u

enum ptp_msg_type {
    PTP_MSG_SYNC = 0x0,
    PTP_MSG_DELAY_REQ = 0x1,
    PTP_MSG_FOLLOW_UP = 0x8,
    PTP_MSG_DELAY_RESP = 0x9,
    PTP_MSG_ANNOUNCE = 0xb
};

enum ptp_decode_result {
    PTP_DECODE_OK = 0,
    PTP_DECODE_NOT_PTP = 1,
    PTP_DECODE_INVALID = 2
};

struct ptp_clock_id {
    uint8_t bytes[8];
};

struct ptp_port_id {
    struct ptp_clock_id clock;
    uint16_t port;
};

struct ptp_timestamp {
    uint64_t seconds;
    uint32_t nanos;
};

struct ptp_announce {
    uint8_t priority1;
    struct ptp_clock_id grandmaster;
    uint16_t steps_removed;
};

struct ptp_frame {
    uint8_t source_mac[6];
    uint8_t message_type;
    uint16_t sequence_id;
    struct ptp_port_id source;
    int64_t correction_fs; /* scaled nanoseconds, 2^-16 ns units */
    struct ptp_timestamp timestamp;
    struct ptp_port_id requesting;
    struct ptp_announce announce;
};

struct ptp_clock_id ptp_clock_id_from_mac(const uint8_t mac[6]);
int ptp_clock_id_equal(const struct ptp_clock_id *a, const struct ptp_clock_id *b);
int ptp_port_id_equal(const struct ptp_port_id *a, const struct ptp_port_id *b);
int ptp_frame_decode(const uint8_t *frame, size_t frame_len, struct ptp_frame *out);
int ptp_frame_encode(const struct ptp_frame *frame, uint8_t *out, size_t capacity,
                     size_t *out_len);

#endif
