#ifndef SAFE_PTP_PTP_NODE_H
#define SAFE_PTP_PTP_NODE_H

#include "ptp_select.h"
#include "ptp_servo.h"
#include "ptp_wire.h"

#include <stdint.h>

#define PTP_NODE_PORT_COUNT 2
#define PTP_SYNC_INTERVAL_NS 1000000ULL      /* 1 kHz */
#define PTP_SYNC_TIMEOUT_NS 10000000ULL      /* ten missed Sync intervals */
#define PTP_DELAY_REQ_INTERVAL_NS 10000000ULL /* 100 Hz delay refresh */

struct ptp_node_config {
    struct ptp_clock_id own_clock;
    uint8_t priority;
    uint8_t enabled[PTP_NODE_PORT_COUNT];
    uint16_t port_number[PTP_NODE_PORT_COUNT];
    uint8_t mac[PTP_NODE_PORT_COUNT][6];
};

struct ptp_node_io {
    void *ctx;
    void (*send)(void *ctx, unsigned port, const uint8_t *frame, size_t len,
                 uint64_t tag);
    void (*step_clock)(void *ctx, int64_t delta_ns);
    void (*adjust_freq)(void *ctx, int32_t ppb);
};

enum ptp_delay_state {
    PTP_DELAY_IDLE = 0,
    PTP_DELAY_WAIT_TX = 1,
    PTP_DELAY_WAIT_RESP = 2
};

struct ptp_node {
    struct ptp_node_config config;
    struct ptp_node_io io;
    struct ptp_candidate own_candidate;
    struct ptp_foreign_record records[PTP_NODE_PORT_COUNT];
    struct ptp_selection selection;
    struct ptp_port_id master_sender;

    uint16_t next_announce_seq;
    uint16_t next_sync_seq;
    uint16_t next_delay_seq;
    uint64_t next_announce_ns[PTP_NODE_PORT_COUNT];
    uint64_t next_sync_ns[PTP_NODE_PORT_COUNT];
    int sync_outstanding[PTP_NODE_PORT_COUNT];
    uint16_t sync_out_seq[PTP_NODE_PORT_COUNT];

    uint64_t next_delay_ns;
    enum ptp_delay_state delay_state;
    uint16_t delay_seq;
    int64_t delay_tx_ns;

    int pending_sync;
    uint16_t pending_sync_seq;
    int64_t pending_sync_rx_ns;
    int64_t pending_sync_corr_fs;
    int have_sync_pair;
    int sync_valid;
    uint64_t last_sync_ns;
    int64_t sync_origin_ns;
    int64_t sync_rx_ns;
    int64_t sync_corr_fs;
    int have_delay;
    int64_t mean_delay_ns;

    struct ptp_servo servo;
    int locked;
};

void ptp_node_init(struct ptp_node *node, const struct ptp_node_config *config,
                   const struct ptp_node_io *io, uint64_t now);
void ptp_node_tick(struct ptp_node *node, uint64_t now);
void ptp_node_receive(struct ptp_node *node, unsigned port, uint64_t now,
                      int64_t rx_ts_ns, const uint8_t *frame, size_t frame_len);
void ptp_node_tx_complete(struct ptp_node *node, uint64_t tag, int64_t tx_ts_ns,
                          uint64_t now);
uint64_t ptp_node_next_deadline(const struct ptp_node *node);

#endif
