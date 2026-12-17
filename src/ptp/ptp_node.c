#include "ptp_node.h"

#include "ptp_math.h"

#define PTP_TX_KIND_SYNC 1u
#define PTP_TX_KIND_DELAY_REQ 2u
#define PTP_TX_KIND_SHIFT 40u
#define PTP_TX_PORT_SHIFT 32u

static uint64_t make_tx_tag(uint8_t kind, uint8_t port, uint16_t seq)
{
    return ((uint64_t)kind << PTP_TX_KIND_SHIFT) | ((uint64_t)port << PTP_TX_PORT_SHIFT) |
           (uint64_t)seq;
}

static uint8_t tag_kind(uint64_t tag)
{
    return (uint8_t)(tag >> PTP_TX_KIND_SHIFT);
}

static uint8_t tag_port(uint64_t tag)
{
    return (uint8_t)(tag >> PTP_TX_PORT_SHIFT);
}

static uint16_t tag_seq(uint64_t tag)
{
    return (uint16_t)tag;
}

static struct ptp_port_id own_port_id(const struct ptp_node *node, unsigned port)
{
    struct ptp_port_id id;

    id.clock = node->config.own_clock;
    id.port = node->config.port_number[port];
    return id;
}

static int port_is_slave(const struct ptp_node *node, unsigned port)
{
    if (node->selection.is_grandmaster != 0) {
        return 0;
    }
    return node->selection.slave_port == (int)port;
}

static int port_is_master(const struct ptp_node *node, unsigned port)
{
    if (node->config.enabled[port] == 0u) {
        return 0;
    }
    return !port_is_slave(node, port);
}

static void zero_bytes(uint8_t *dst, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        dst[i] = 0u;
    }
}

static void zero_message(struct ptp_frame *frame, uint8_t message_type,
                         const struct ptp_node *node, unsigned port, uint16_t seq)
{
    zero_bytes((uint8_t *)frame, sizeof(*frame));
    frame->message_type = message_type;
    frame->sequence_id = seq;
    frame->source = own_port_id(node, port);
    for (size_t i = 0; i < 6u; i++) {
        frame->source_mac[i] = node->config.mac[port][i];
    }
}

static void send_frame(struct ptp_node *node, unsigned port, const struct ptp_frame *frame,
                       uint64_t tag)
{
    uint8_t buffer[PTP_FRAME_MAX];
    size_t length = 0;

    if (ptp_frame_encode(frame, buffer, sizeof(buffer), &length) == 0) {
        node->io.send(node->io.ctx, port, buffer, length, tag);
    }
}

static void send_announce(struct ptp_node *node, unsigned port)
{
    struct ptp_frame frame;
    uint16_t seq = node->next_announce_seq++;

    zero_message(&frame, PTP_MSG_ANNOUNCE, node, port, seq);
    frame.announce.priority1 = node->selection.selected.priority;
    frame.announce.grandmaster = node->selection.selected.grandmaster;
    frame.announce.steps_removed = ptp_selection_master_steps(&node->selection);
    send_frame(node, port, &frame, 0u);
}

static void send_sync(struct ptp_node *node, unsigned port)
{
    struct ptp_frame frame;
    uint16_t seq = node->next_sync_seq++;

    zero_message(&frame, PTP_MSG_SYNC, node, port, seq);
    node->sync_outstanding[port] = 1;
    node->sync_out_seq[port] = seq;
    send_frame(node, port, &frame, make_tx_tag(PTP_TX_KIND_SYNC, (uint8_t)port, seq));
}

static void send_follow_up(struct ptp_node *node, unsigned port, uint16_t seq,
                           int64_t tx_ts_ns)
{
    struct ptp_frame frame;
    struct ptp_timestamp timestamp;

    if (ptp_ns_to_timestamp(tx_ts_ns, &timestamp) != 0) {
        return;
    }
    zero_message(&frame, PTP_MSG_FOLLOW_UP, node, port, seq);
    frame.timestamp = timestamp;
    send_frame(node, port, &frame, 0u);
}

static void send_delay_req(struct ptp_node *node, unsigned port)
{
    struct ptp_frame frame;
    uint16_t seq = node->next_delay_seq++;

    zero_message(&frame, PTP_MSG_DELAY_REQ, node, port, seq);
    node->delay_seq = seq;
    node->delay_state = PTP_DELAY_WAIT_TX;
    send_frame(node, port, &frame, make_tx_tag(PTP_TX_KIND_DELAY_REQ, (uint8_t)port, seq));
}

static void send_delay_resp(struct ptp_node *node, unsigned port,
                            const struct ptp_frame *request, int64_t rx_ts_ns)
{
    struct ptp_frame frame;
    struct ptp_timestamp timestamp;

    if (ptp_ns_to_timestamp(rx_ts_ns, &timestamp) != 0) {
        return;
    }
    zero_message(&frame, PTP_MSG_DELAY_RESP, node, port, request->sequence_id);
    frame.timestamp = timestamp;
    frame.requesting = request->source;
    send_frame(node, port, &frame, 0u);
}

static int sender_equal(const struct ptp_port_id *a, const struct ptp_port_id *b)
{
    if (ptp_port_id_equal(a, b)) {
        return 1;
    }
    return 0;
}

static int timing_changed(const struct ptp_selection *old_sel,
                          const struct ptp_port_id *old_sender,
                          const struct ptp_selection *new_sel,
                          const struct ptp_port_id *new_sender)
{
    if (old_sel->is_grandmaster != new_sel->is_grandmaster) {
        return 1;
    }
    if (old_sel->slave_port != new_sel->slave_port) {
        return 1;
    }
    if (ptp_candidate_compare(&old_sel->selected, &new_sel->selected) != 0) {
        return 1;
    }
    if (new_sel->is_grandmaster != 0) {
        return 0;
    }
    return !sender_equal(old_sender, new_sender);
}

static void clear_acquisition(struct ptp_node *node, uint64_t now)
{
    node->sync_valid = 0;
    node->pending_sync = 0;
    node->have_sync_pair = 0;
    node->have_delay = 0;
    node->mean_delay_ns = 0;
    node->delay_state = PTP_DELAY_IDLE;
    node->locked = 0;
    node->next_delay_ns = now;
    ptp_servo_reset(&node->servo);
}

static void recompute_selection(struct ptp_node *node, uint64_t now)
{
    struct ptp_selection old_sel = node->selection;
    struct ptp_port_id old_sender = node->master_sender;
    int old_master[PTP_NODE_PORT_COUNT];
    struct ptp_selection new_sel;
    struct ptp_port_id new_sender;

    for (unsigned p = 0; p < PTP_NODE_PORT_COUNT; p++) {
        old_master[p] = port_is_master(node, p);
    }
    ptp_selection_compute(&node->own_candidate, node->records, &new_sel);
    zero_bytes((uint8_t *)&new_sender, sizeof(new_sender));
    if (new_sel.is_grandmaster == 0) {
        new_sender = node->records[new_sel.slave_port].sender;
    }
    node->selection = new_sel;
    node->master_sender = new_sender;

    if (!timing_changed(&old_sel, &old_sender, &new_sel, &new_sender)) {
        return;
    }

    clear_acquisition(node, now);
    if (new_sel.is_grandmaster == 0) {
        /* A new slave starts with no residual frequency trim. */
        node->io.adjust_freq(node->io.ctx, 0);
    }
    for (unsigned p = 0; p < PTP_NODE_PORT_COUNT; p++) {
        int new_master = port_is_master(node, p);
        if (new_master != old_master[p]) {
            node->sync_outstanding[p] = 0;
        }
        if (new_master != 0) {
            node->next_announce_ns[p] = now;
        }
        if (new_master != 0 && old_master[p] == 0) {
            node->next_sync_ns[p] = now;
        }
    }
}

void ptp_node_init(struct ptp_node *node, const struct ptp_node_config *config,
                   const struct ptp_node_io *io, uint64_t now)
{
    zero_bytes((uint8_t *)node, sizeof(*node));
    node->config = *config;
    node->io = *io;
    node->own_candidate.priority = config->priority;
    node->own_candidate.grandmaster = config->own_clock;
    node->selection.is_grandmaster = 1;
    node->selection.slave_port = -1;
    node->selection.selected = node->own_candidate;
    node->selection.selected_steps = 0;
    node->next_delay_ns = now;
    ptp_servo_reset(&node->servo);
    for (unsigned p = 0; p < PTP_NODE_PORT_COUNT; p++) {
        node->next_announce_ns[p] = now;
        node->next_sync_ns[p] = now;
    }
    node->delay_state = PTP_DELAY_IDLE;
}

void ptp_node_tx_complete(struct ptp_node *node, uint64_t tag, int64_t tx_ts_ns,
                          uint64_t now)
{
    uint8_t kind = tag_kind(tag);
    uint8_t port = tag_port(tag);
    uint16_t seq = tag_seq(tag);

    (void)now;
    if (port >= PTP_NODE_PORT_COUNT) {
        return;
    }
    if (kind == PTP_TX_KIND_SYNC) {
        if (node->sync_outstanding[port] == 0) {
            return;
        }
        if (port_is_master(node, port) == 0) {
            return;
        }
        if (seq != node->sync_out_seq[port]) {
            return;
        }
        node->sync_outstanding[port] = 0;
        send_follow_up(node, port, seq, tx_ts_ns);
        return;
    }
    if (kind == PTP_TX_KIND_DELAY_REQ) {
        if (node->selection.is_grandmaster != 0) {
            return;
        }
        if ((int)port != node->selection.slave_port) {
            return;
        }
        if (node->delay_state != PTP_DELAY_WAIT_TX) {
            return;
        }
        if (seq != node->delay_seq) {
            return;
        }
        node->delay_tx_ns = tx_ts_ns;
        node->delay_state = PTP_DELAY_WAIT_RESP;
    }
}

static void handle_sync(struct ptp_node *node, const struct ptp_frame *frame,
                        int64_t rx_ts_ns)
{
    node->pending_sync = 1;
    node->pending_sync_seq = frame->sequence_id;
    node->pending_sync_rx_ns = rx_ts_ns;
    node->pending_sync_corr_fs = frame->correction_fs;
}

static void apply_servo_sample(struct ptp_node *node, int64_t offset_ns)
{
    struct ptp_servo_action action;

    ptp_servo_update(&node->servo, offset_ns, &action);
    if (action.has_step != 0) {
        node->io.step_clock(node->io.ctx, action.step_ns);
    }
    node->io.adjust_freq(node->io.ctx, action.frequency_ppb);
    node->locked = 1;
}

static void handle_follow_up(struct ptp_node *node, const struct ptp_frame *frame,
                             uint64_t now)
{
    int64_t origin_ns = 0;
    int64_t t1_ns;
    int64_t offset_ns;

    if (node->pending_sync == 0) {
        return;
    }
    if (frame->sequence_id != node->pending_sync_seq) {
        return;
    }
    if (ptp_timestamp_to_ns(&frame->timestamp, &origin_ns) != 0) {
        return;
    }
    node->pending_sync = 0;
    node->sync_corr_fs = node->pending_sync_corr_fs + frame->correction_fs;
    node->sync_origin_ns = origin_ns;
    node->sync_rx_ns = node->pending_sync_rx_ns;
    node->have_sync_pair = 1;
    node->sync_valid = 1;
    node->last_sync_ns = now;

    if (node->have_delay == 0) {
        return;
    }
    t1_ns = origin_ns + ptp_correction_to_ns(node->sync_corr_fs);
    offset_ns = (node->sync_rx_ns - t1_ns) - node->mean_delay_ns;
    apply_servo_sample(node, offset_ns);
}

static void handle_delay_resp(struct ptp_node *node, const struct ptp_frame *frame,
                              unsigned port)
{
    struct ptp_port_id local = own_port_id(node, port);
    struct ptp_e2e_result result;
    int64_t t4_ns = 0;

    if (node->delay_state != PTP_DELAY_WAIT_RESP) {
        return;
    }
    if (frame->sequence_id != node->delay_seq) {
        return;
    }
    if (!ptp_port_id_equal(&frame->requesting, &local)) {
        return;
    }
    if (ptp_timestamp_to_ns(&frame->timestamp, &t4_ns) != 0) {
        return;
    }
    if (ptp_e2e_compute(node->sync_origin_ns, node->sync_rx_ns, node->delay_tx_ns, t4_ns,
                        node->sync_corr_fs, frame->correction_fs, &result) != 0) {
        node->delay_state = PTP_DELAY_IDLE;
        return;
    }
    node->mean_delay_ns = result.mean_path_delay_ns;
    node->have_delay = 1;
    node->delay_state = PTP_DELAY_IDLE;
}

void ptp_node_receive(struct ptp_node *node, unsigned port, uint64_t now,
                      int64_t rx_ts_ns, const uint8_t *frame_bytes, size_t frame_len)
{
    struct ptp_frame frame;

    if (port >= PTP_NODE_PORT_COUNT) {
        return;
    }
    if (node->config.enabled[port] == 0u) {
        return;
    }
    if (ptp_frame_decode(frame_bytes, frame_len, &frame) != PTP_DECODE_OK) {
        return;
    }

    if (frame.message_type == PTP_MSG_ANNOUNCE) {
        if (ptp_foreign_record_install(&node->records[port], &frame, now) == 0) {
            recompute_selection(node, now);
        }
        return;
    }
    if (frame.message_type == PTP_MSG_DELAY_REQ) {
        if (port_is_master(node, port)) {
            send_delay_resp(node, port, &frame, rx_ts_ns);
        }
        return;
    }
    if (node->selection.is_grandmaster != 0) {
        return;
    }
    if ((int)port != node->selection.slave_port) {
        return;
    }
    if (!ptp_port_id_equal(&frame.source, &node->master_sender)) {
        return;
    }

    if (frame.message_type == PTP_MSG_SYNC) {
        handle_sync(node, &frame, rx_ts_ns);
        return;
    }
    if (frame.message_type == PTP_MSG_FOLLOW_UP) {
        handle_follow_up(node, &frame, now);
        return;
    }
    /* The remaining decoded type is Delay_Resp. */
    handle_delay_resp(node, &frame, port);
}

void ptp_node_tick(struct ptp_node *node, uint64_t now)
{
    int expired = 0;

    for (unsigned p = 0; p < PTP_NODE_PORT_COUNT; p++) {
        if (ptp_foreign_record_expire(&node->records[p], now) != 0) {
            expired = 1;
        }
    }
    if (expired != 0) {
        recompute_selection(node, now);
    }

    if (node->selection.is_grandmaster == 0) {
        if (node->sync_valid != 0) {
            if (now - node->last_sync_ns >= PTP_SYNC_TIMEOUT_NS) {
                clear_acquisition(node, now);
            }
        }
    }

    for (unsigned p = 0; p < PTP_NODE_PORT_COUNT; p++) {
        if (port_is_master(node, p) == 0) {
            continue;
        }
        if (now >= node->next_announce_ns[p]) {
            send_announce(node, p);
            node->next_announce_ns[p] = now + PTP_ANNOUNCE_INTERVAL_NS;
        }
        if (node->sync_outstanding[p] != 0) {
            continue;
        }
        if (now >= node->next_sync_ns[p]) {
            send_sync(node, p);
            node->next_sync_ns[p] = now + PTP_SYNC_INTERVAL_NS;
        }
    }

    if (node->selection.is_grandmaster != 0) {
        return;
    }
    if (node->sync_valid == 0) {
        return;
    }
    if (node->delay_state != PTP_DELAY_IDLE) {
        return;
    }
    if (now < node->next_delay_ns) {
        return;
    }
    send_delay_req(node, (unsigned)node->selection.slave_port);
    node->next_delay_ns = now + PTP_DELAY_REQ_INTERVAL_NS;
}

static uint64_t min_u64(uint64_t a, uint64_t b)
{
    if (a < b) {
        return a;
    }
    return b;
}

uint64_t ptp_node_next_deadline(const struct ptp_node *node)
{
    uint64_t deadline = UINT64_MAX;

    for (unsigned p = 0; p < PTP_NODE_PORT_COUNT; p++) {
        if (node->records[p].valid != 0) {
            deadline = min_u64(deadline, node->records[p].expiry_ns);
        }
        if (port_is_master(node, p) == 0) {
            continue;
        }
        deadline = min_u64(deadline, node->next_announce_ns[p]);
        if (node->sync_outstanding[p] == 0) {
            deadline = min_u64(deadline, node->next_sync_ns[p]);
        }
    }

    if (node->selection.is_grandmaster != 0) {
        return deadline;
    }
    if (node->sync_valid != 0) {
        deadline = min_u64(deadline, node->last_sync_ns + PTP_SYNC_TIMEOUT_NS);
        if (node->delay_state == PTP_DELAY_IDLE) {
            deadline = min_u64(deadline, node->next_delay_ns);
        }
    }
    return deadline;
}
