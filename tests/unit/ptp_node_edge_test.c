#include "src/ptp/ptp_node.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,          \
                          __LINE__, #cond);                                       \
            failures++;                                                           \
        }                                                                         \
    } while (0)

#define MAX_SENT 32

struct fake_io {
    unsigned sends;
    struct ptp_frame frames[MAX_SENT];
    uint64_t tags[MAX_SENT];
    int64_t steps;
    unsigned step_calls;
    int32_t freq;
    unsigned freq_calls;
};

static struct ptp_clock_id clock_id(unsigned last)
{
    struct ptp_clock_id id = { { 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x00 } };
    id.bytes[7] = (uint8_t)last;
    return id;
}

static void fake_send(void *ctx, unsigned port, const uint8_t *frame, size_t len,
                      uint64_t tag)
{
    struct fake_io *io = ctx;
    (void)port;
    if (io->sends < MAX_SENT) {
        struct ptp_frame decoded;
        if (ptp_frame_decode(frame, len, &decoded) != PTP_DECODE_OK) {
            failures++;
            (void)fprintf(stderr, "fake_send: encoded frame did not decode\n");
        } else {
            io->frames[io->sends] = decoded;
        }
        io->tags[io->sends] = tag;
        io->sends++;
    }
}

static void fake_step(void *ctx, int64_t delta)
{
    struct fake_io *io = ctx;
    io->steps += delta;
    io->step_calls++;
}

static void fake_freq(void *ctx, int32_t ppb)
{
    struct fake_io *io = ctx;
    io->freq = ppb;
    io->freq_calls++;
}

static struct ptp_node_io make_io(struct fake_io *fake)
{
    struct ptp_node_io io;
    io.ctx = fake;
    io.send = fake_send;
    io.step_clock = fake_step;
    io.adjust_freq = fake_freq;
    return io;
}

static struct ptp_node_config config(unsigned clock_last, uint8_t priority,
                                     uint8_t enable0, uint8_t enable1)
{
    struct ptp_node_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.own_clock = clock_id(clock_last);
    cfg.priority = priority;
    cfg.enabled[0] = enable0;
    cfg.enabled[1] = enable1;
    cfg.port_number[0] = 1;
    cfg.port_number[1] = 2;
    for (unsigned p = 0; p < 2; p++) {
        cfg.mac[p][0] = 0x02;
        cfg.mac[p][4] = (uint8_t)clock_last;
        cfg.mac[p][5] = (uint8_t)p;
    }
    return cfg;
}

static void init_node(struct ptp_node *node, struct fake_io *fake,
                      const struct ptp_node_config *cfg, uint64_t now)
{
    memset(fake, 0, sizeof(*fake));
    struct ptp_node_io io = make_io(fake);
    ptp_node_init(node, cfg, &io, now);
}

static uint64_t tx_tag(unsigned kind, unsigned port, unsigned seq)
{
    return ((uint64_t)kind << 40) | ((uint64_t)port << 32) | (uint64_t)seq;
}

static struct ptp_frame make_frame(uint8_t type, unsigned clock_last, unsigned port,
                                   uint16_t seq)
{
    struct ptp_frame f;
    memset(&f, 0, sizeof(f));
    f.message_type = type;
    f.sequence_id = seq;
    f.source.clock = clock_id(clock_last);
    f.source.port = (uint16_t)port;
    f.timestamp.seconds = 100;
    f.timestamp.nanos = 500;
    f.requesting.clock = clock_id(clock_last);
    f.requesting.port = (uint16_t)port;
    f.announce.priority1 = 10;
    f.announce.grandmaster = clock_id(clock_last);
    f.announce.steps_removed = 0;
    return f;
}

static void deliver(struct ptp_node *node, unsigned port, uint64_t now, int64_t rx_ts,
                    const struct ptp_frame *frame)
{
    uint8_t buf[128];
    size_t len = 0;
    CHECK(ptp_frame_encode(frame, buf, sizeof(buf), &len) == 0);
    ptp_node_receive(node, port, now, rx_ts, buf, len);
}

/* Make node master on port 0 (single enabled port). Tick once to emit
 * Announce and Sync. Sync is the second emitted frame and carries a tag. */
static struct ptp_node make_master(struct fake_io *fake, struct ptp_node_config *cfg)
{
    struct ptp_node node;
    *cfg = config(1, 10, 1, 0);
    init_node(&node, fake, cfg, 0);
    ptp_node_tick(&node, 0);
    return node;
}

/* Node B (clock 2, priority 50) receives a better Announce from node A
 * (clock 1, priority 10) on port 1, becoming a slave on port 1. */
static struct ptp_node make_slave(struct fake_io *fake, struct ptp_node_config *cfg)
{
    struct ptp_node node;
    *cfg = config(2, 50, 1, 1);
    init_node(&node, fake, cfg, 0);
    struct ptp_frame ann = make_frame(PTP_MSG_ANNOUNCE, 1, 2, 0);
    deliver(&node, 1, 0, 0, &ann);
    return node;
}

static void test_master_sends_and_completions(void)
{
    struct fake_io fake;
    struct ptp_node_config cfg;
    struct ptp_node node = make_master(&fake, &cfg);

    CHECK(fake.sends == 2);
    CHECK(fake.frames[0].message_type == PTP_MSG_ANNOUNCE);
    CHECK(fake.frames[1].message_type == PTP_MSG_SYNC);
    uint64_t sync_tag = fake.tags[1];

    unsigned sends = fake.sends;
    ptp_node_tx_complete(&node, tx_tag(1, 2, 0), 100, 0);
    CHECK(fake.sends == sends);
    ptp_node_tx_complete(&node, tx_tag(1, 0, 99), 100, 0);
    CHECK(fake.sends == sends);
    ptp_node_tx_complete(&node, sync_tag, -1, 0);
    CHECK(fake.sends == sends);
    CHECK(node.sync_outstanding[0] == 0);

    /* Sync due while the previous Sync is still outstanding: only Announce
     * processing happens in this tick. */
    fake.sends = 0;
    node.next_sync_ns[0] = 10;
    node.next_announce_ns[0] = 1000;
    ptp_node_tick(&node, 20);
    CHECK(fake.sends == 1);
    CHECK(fake.frames[0].message_type == PTP_MSG_SYNC);
    CHECK(node.sync_outstanding[0] == 1);
    uint16_t seq = node.sync_out_seq[0];
    node.next_sync_ns[0] = 30;
    ptp_node_tick(&node, 40);
    CHECK(fake.sends == 1); /* sync still outstanding, no announce due */

    ptp_node_tx_complete(&node, tx_tag(1, 0, seq), 5000, 40);
    CHECK(fake.sends == 2);
    CHECK(fake.frames[1].message_type == PTP_MSG_FOLLOW_UP);
    CHECK(fake.frames[1].sequence_id == seq);
    CHECK(fake.frames[1].timestamp.seconds == 0);
    CHECK(fake.frames[1].timestamp.nanos == 5000);

    /* Delay_Req TX completion while grandmaster is ignored, and unknown tag
     * kinds are ignored. */
    ptp_node_tx_complete(&node, tx_tag(2, 0, 0), 7000, 40);
    ptp_node_tx_complete(&node, tx_tag(3, 0, 0), 7000, 40);
    CHECK(fake.sends == 2);
}

static void test_master_delay_resp_and_receive_rejections(void)
{
    struct fake_io fake;
    struct ptp_node_config cfg;
    struct ptp_node node = make_master(&fake, &cfg);
    struct ptp_frame dreq = make_frame(PTP_MSG_DELAY_REQ, 9, 1, 42);

    unsigned sends = fake.sends;
    deliver(&node, 0, 10, -1, &dreq);
    CHECK(fake.sends == sends);
    deliver(&node, 0, 10, 12345, &dreq);
    CHECK(fake.sends == sends + 1);
    CHECK(fake.frames[fake.sends - 1].message_type == PTP_MSG_DELAY_RESP);
    CHECK(fake.frames[fake.sends - 1].sequence_id == 42);
    CHECK(fake.frames[fake.sends - 1].timestamp.nanos == 12345);

    /* A grandmaster ignores synchronization messages. */
    sends = fake.sends;
    struct ptp_frame sync = make_frame(PTP_MSG_SYNC, 9, 1, 1);
    deliver(&node, 0, 11, 1000, &sync);
    CHECK(fake.sends == sends);

    /* Invalid port, disabled port, and malformed frame are ignored. */
    ptp_node_receive(&node, 2, 0, 0, NULL, 0);
    ptp_node_receive(&node, 1, 0, 0, NULL, 0);
    uint8_t junk[60];
    memset(junk, 0, sizeof(junk));
    ptp_node_receive(&node, 0, 0, 0, junk, sizeof(junk));
    CHECK(fake.sends == sends);
}

static void test_invalid_config_drops_sends(void)
{
    struct fake_io fake;
    struct ptp_node_config cfg = config(1, 0, 1, 0);
    struct ptp_node node;
    init_node(&node, &fake, &cfg, 0);
    ptp_node_tick(&node, 0);
    /* Announce priority 0 fails encoding; Sync still encodes and sends. */
    CHECK(fake.sends == 1);
    CHECK(fake.frames[0].message_type == PTP_MSG_SYNC);

    struct fake_io fake2;
    struct ptp_node_config cfg2 = config(1, 10, 1, 0);
    memset(cfg2.own_clock.bytes, 0, 8);
    struct ptp_node node2;
    init_node(&node2, &fake2, &cfg2, 0);
    ptp_node_tick(&node2, 0);
    CHECK(fake2.sends == 0);
}

static void test_slave_transitions_and_announce_handling(void)
{
    struct fake_io fake;
    struct ptp_node_config cfg;
    struct ptp_node node = make_slave(&fake, &cfg);

    CHECK(node.selection.is_grandmaster == 0);
    CHECK(node.selection.slave_port == 1);
    CHECK(node.master_sender.port == 2);

    /* Announce with too many steps is rejected without changing selection. */
    struct ptp_frame bad_ann = make_frame(PTP_MSG_ANNOUNCE, 1, 2, 1);
    bad_ann.announce.steps_removed = 0xfffe;
    unsigned sends = fake.sends;
    deliver(&node, 1, 1, 0, &bad_ann);
    CHECK(node.selection.slave_port == 1);
    CHECK(node.master_sender.port == 2);
    CHECK(fake.sends == sends);

    /* Better candidate arrives on port 0: slave port moves. */
    struct ptp_frame better = make_frame(PTP_MSG_ANNOUNCE, 4, 2, 2);
    better.announce.priority1 = 5;
    better.announce.grandmaster = clock_id(4);
    better.announce.steps_removed = 1;
    deliver(&node, 0, 2, 0, &better);
    CHECK(node.selection.is_grandmaster == 0);
    CHECK(node.selection.slave_port == 0);
    CHECK(node.master_sender.clock.bytes[7] == 4);
    CHECK(node.master_sender.port == 2);

    /* Same winner but a different sender port identity on the same port:
     * timing changes because the selected master sender changed. */
    struct ptp_frame new_sender = better;
    new_sender.source.port = 3;
    deliver(&node, 0, 3, 0, &new_sender);
    CHECK(node.selection.slave_port == 0);
    CHECK(node.master_sender.port == 3);
}

static void test_slave_receive_rejections(void)
{
    struct fake_io fake;
    struct ptp_node_config cfg;
    struct ptp_node node = make_slave(&fake, &cfg);
    struct ptp_frame sync = make_frame(PTP_MSG_SYNC, 1, 2, 5);

    /* Wrong source on slave port. */
    struct ptp_frame wrong = sync;
    wrong.source.clock = clock_id(9);
    deliver(&node, 1, 10, 1000, &wrong);
    CHECK(node.pending_sync == 0);

    /* Correct Sync on master port is ignored for synchronization. */
    deliver(&node, 0, 10, 1000, &sync);
    CHECK(node.pending_sync == 0);

    /* Delay_Req on a slave port gets no response. */
    struct ptp_frame dreq = make_frame(PTP_MSG_DELAY_REQ, 7, 1, 3);
    unsigned sends = fake.sends;
    deliver(&node, 1, 10, 1000, &dreq);
    CHECK(fake.sends == sends);

    /* Follow_Up without a pending Sync is ignored. */
    struct ptp_frame fu = make_frame(PTP_MSG_FOLLOW_UP, 1, 2, 5);
    deliver(&node, 1, 10, 1000, &fu);
    CHECK(node.sync_valid == 0);

    /* Sync then Follow_Up with wrong sequence. */
    deliver(&node, 1, 11, 1000, &sync);
    CHECK(node.pending_sync == 1);
    struct ptp_frame fu_wrong = fu;
    fu_wrong.sequence_id = 6;
    deliver(&node, 1, 12, 1000, &fu_wrong);
    CHECK(node.pending_sync == 1);
    CHECK(node.sync_valid == 0);

    /* Follow_Up with an out-of-range timestamp is rejected. */
    struct ptp_frame fu_far = fu;
    fu_far.timestamp.seconds = 5000000000ULL;
    deliver(&node, 1, 13, 1000, &fu_far);
    CHECK(node.pending_sync == 1);
    CHECK(node.sync_valid == 0);

    /* Matching Follow_Up is accepted; no delay sample yet. */
    deliver(&node, 1, 14, 1000, &fu);
    CHECK(node.pending_sync == 0);
    CHECK(node.have_sync_pair == 1);
    CHECK(node.sync_valid == 1);
    CHECK(node.have_delay == 0);
    CHECK(node.locked == 0);
}

static void test_slave_delay_resp_rejections(void)
{
    struct fake_io fake;
    struct ptp_node_config cfg;
    struct ptp_node node = make_slave(&fake, &cfg);

    struct ptp_frame resp = make_frame(PTP_MSG_DELAY_RESP, 1, 2, 7);
    resp.requesting.clock = clock_id(2);
    resp.requesting.port = 2; /* local slave port 1 identity */
    unsigned freq_calls = fake.freq_calls;

    /* Idle state rejects Delay_Resp. */
    deliver(&node, 1, 10, 0, &resp);
    CHECK(node.delay_state == PTP_DELAY_IDLE);

    /* Arrange WAIT_RESP state. */
    node.delay_state = PTP_DELAY_WAIT_RESP;
    node.delay_seq = 7;
    node.delay_tx_ns = 5000;
    node.sync_origin_ns = 1000;
    node.sync_rx_ns = 4000;
    node.sync_corr_fs = 0;
    node.have_sync_pair = 1;

    struct ptp_frame wrong_seq = resp;
    wrong_seq.sequence_id = 8;
    deliver(&node, 1, 11, 0, &wrong_seq);
    CHECK(node.delay_state == PTP_DELAY_WAIT_RESP);

    struct ptp_frame wrong_req = resp;
    wrong_req.requesting.port = 1;
    deliver(&node, 1, 12, 0, &wrong_req);
    CHECK(node.delay_state == PTP_DELAY_WAIT_RESP);

    struct ptp_frame far_resp = resp;
    far_resp.timestamp.seconds = 5000000000ULL;
    deliver(&node, 1, 13, 0, &far_resp);
    CHECK(node.delay_state == PTP_DELAY_WAIT_RESP);

    /* t4 far before t3 produces a negative delay and is rejected. */
    struct ptp_frame negative = resp;
    negative.timestamp.seconds = 0;
    negative.timestamp.nanos = 0;
    node.delay_tx_ns = 1000000;
    deliver(&node, 1, 14, 0, &negative);
    CHECK(node.delay_state == PTP_DELAY_IDLE);
    CHECK(fake.freq_calls == freq_calls);

    /* Valid sample is accepted and updates the servo. */
    node.delay_state = PTP_DELAY_WAIT_TX;
    CHECK(node.delay_seq == 7);
    ptp_node_tx_complete(&node, tx_tag(2, 2, 7), 5000, 14);
    CHECK(node.delay_state == PTP_DELAY_WAIT_TX); /* port 2 is invalid */
    ptp_node_tx_complete(&node, tx_tag(2, 0, 7), 5000, 14); /* wrong port */
    CHECK(node.delay_state == PTP_DELAY_WAIT_TX);
    ptp_node_tx_complete(&node, tx_tag(2, 1, 6), 5000, 14); /* wrong seq */
    CHECK(node.delay_state == PTP_DELAY_WAIT_TX);
    ptp_node_tx_complete(&node, tx_tag(2, 1, 7), 5000, 14);
    CHECK(node.delay_state == PTP_DELAY_WAIT_RESP);
    ptp_node_tx_complete(&node, tx_tag(2, 1, 7), 5000, 14);
    CHECK(node.delay_state == PTP_DELAY_WAIT_RESP); /* duplicate completion ignored */
    deliver(&node, 1, 15, 0, &resp);
    CHECK(node.delay_state == PTP_DELAY_IDLE);
    CHECK(node.have_delay == 1);
    CHECK(fake.freq_calls == freq_calls);

    /* The next Follow_Up applies the servo using the measured delay. */
    struct ptp_frame sync = make_frame(PTP_MSG_SYNC, 1, 2, 20);
    struct ptp_frame fu = make_frame(PTP_MSG_FOLLOW_UP, 1, 2, 20);
    fu.timestamp.seconds = 0;
    fu.timestamp.nanos = 9000;
    deliver(&node, 1, 16, 10000, &sync);
    deliver(&node, 1, 17, 0, &fu);
    CHECK(fake.freq_calls > freq_calls);
}

static void test_tx_complete_sync_rejections(void)
{
    struct fake_io fake;
    struct ptp_node_config cfg;
    struct ptp_node node = make_slave(&fake, &cfg);

    /* Port 1 is a slave port, so a Sync completion there is stale even if
     * marked outstanding. */
    node.sync_outstanding[1] = 1;
    node.sync_out_seq[1] = 9;
    unsigned sends = fake.sends;
    ptp_node_tx_complete(&node, tx_tag(1, 1, 9), 100, 0);
    CHECK(fake.sends == sends);

    node.sync_outstanding[0] = 1;
    node.sync_out_seq[0] = 9;
    ptp_node_tx_complete(&node, tx_tag(1, 0, 8), 100, 0);
    CHECK(fake.sends == sends);
    ptp_node_tx_complete(&node, tx_tag(1, 0, 9), 100, 0);
    CHECK(fake.sends == sends + 1);
    CHECK(fake.frames[fake.sends - 1].message_type == PTP_MSG_FOLLOW_UP);
}

int main(void)
{
    test_master_sends_and_completions();
    test_master_delay_resp_and_receive_rejections();
    test_invalid_config_drops_sends();
    test_slave_transitions_and_announce_handling();
    test_slave_receive_rejections();
    test_slave_delay_resp_rejections();
    test_tx_complete_sync_rejections();
    if (failures != 0) {
        (void)fprintf(stderr, "%d node edge checks failed\n", failures);
        return 1;
    }
    (void)printf("node edge tests passed\n");
    return 0;
}
