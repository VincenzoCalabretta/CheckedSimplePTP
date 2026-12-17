#include "src/ptp/ptp_node.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIM_NODES 3
#define SIM_LINKS 2
#define SIM_EVENTS 32768
#define SIM_FRAME_MAX 68u
#define TX_DELAY_NS 1000ULL
#define RX_DELAY_NS 4000ULL
#define NS_PER_SCALED 1000LL

enum event_kind { EV_RX = 1, EV_TX_DONE = 2 };

struct sim_event {
    uint64_t time;
    uint8_t kind;
    uint8_t node;
    uint8_t port;
    uint8_t link;
    uint16_t len;
    uint8_t frame[SIM_FRAME_MAX];
    uint64_t tag;
};

struct sim;

struct sim_io_ctx {
    struct sim *sim;
    unsigned node;
};

struct sim_node {
    struct ptp_node node;
    struct sim_io_ctx io_ctx;
    int64_t drift_ppb;
    int64_t adj_ppb;
    int64_t offset_scaled; /* 0.001 ns units relative to reference time */
    int64_t initial_offset_ns;
    int down;
    uint64_t last_update;
};

struct sim {
    uint64_t now;
    uint64_t end;
    int failures;
    int link_down[SIM_LINKS];
    struct sim_event events[SIM_EVENTS];
    size_t event_count;
    struct sim_node nodes[SIM_NODES];
    unsigned max_events;
};

static const uint8_t enabled_cfg[SIM_NODES][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 } };
static const uint8_t priority_cfg[SIM_NODES] = { 10, 20, 30 };
static const int64_t initial_offset_cfg[SIM_NODES] = { 0, 500000, 900000 };
static const int64_t drift_cfg[SIM_NODES] = { 0, 100000, -80000 };

static void check(int condition, const char *message)
{
    if (!condition) {
        (void)fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

static int64_t local_time(const struct sim *sim, unsigned node)
{
    return (int64_t)sim->now + sim->nodes[node].offset_scaled / NS_PER_SCALED;
}

static int64_t offset_between(const struct sim *sim, unsigned a, unsigned b)
{
    return local_time(sim, a) - local_time(sim, b);
}

static void add_event(struct sim *sim, const struct sim_event *event)
{
    if (sim->event_count >= SIM_EVENTS) {
        (void)fprintf(stderr, "simulation event queue overflow\n");
        exit(1);
    }
    sim->events[sim->event_count++] = *event;
    if (sim->event_count > sim->max_events) {
        sim->max_events = (unsigned)sim->event_count;
    }
}

static void node_step_clock(void *ctx, int64_t delta_ns)
{
    struct sim_io_ctx *io = ctx;
    io->sim->nodes[io->node].offset_scaled += delta_ns * NS_PER_SCALED;
}

static void node_adjust_freq(void *ctx, int32_t ppb)
{
    struct sim_io_ctx *io = ctx;
    io->sim->nodes[io->node].adj_ppb = ppb;
}

static int out_link(unsigned node, unsigned port, unsigned *link, unsigned *peer_node,
                    unsigned *peer_port)
{
    if (node == 0u && port == 0u) {
        *link = 0;
        *peer_node = 1;
        *peer_port = 1;
        return 0;
    }
    if (node == 1u && port == 1u) {
        *link = 0;
        *peer_node = 0;
        *peer_port = 0;
        return 0;
    }
    if (node == 1u && port == 0u) {
        *link = 1;
        *peer_node = 2;
        *peer_port = 1;
        return 0;
    }
    if (node == 2u && port == 1u) {
        *link = 1;
        *peer_node = 1;
        *peer_port = 0;
        return 0;
    }
    return -1;
}

static void node_send(void *ctx, unsigned port, const uint8_t *frame, size_t len,
                      uint64_t tag)
{
    struct sim_io_ctx *io = ctx;
    struct sim *sim = io->sim;
    unsigned link = 0;
    unsigned peer_node = 0;
    unsigned peer_port = 0;

    if (out_link(io->node, port, &link, &peer_node, &peer_port) != 0) {
        (void)fprintf(stderr, "node %u sent on passive port %u\n", io->node, port);
        sim->failures++;
        return;
    }
    if (len > SIM_FRAME_MAX) {
        (void)fprintf(stderr, "frame too large\n");
        sim->failures++;
        return;
    }
    if (tag != 0u) {
        struct sim_event done;
        memset(&done, 0, sizeof(done));
        done.time = sim->now + TX_DELAY_NS;
        done.kind = EV_TX_DONE;
        done.node = (uint8_t)io->node;
        done.port = (uint8_t)port;
        done.tag = tag;
        add_event(sim, &done);
    }
    if (sim->link_down[link] != 0) {
        return;
    }
    struct sim_event rx;
    memset(&rx, 0, sizeof(rx));
    rx.time = sim->now + RX_DELAY_NS;
    rx.kind = EV_RX;
    rx.node = (uint8_t)peer_node;
    rx.port = (uint8_t)peer_port;
    rx.link = (uint8_t)link;
    rx.len = (uint16_t)len;
    memcpy(rx.frame, frame, len);
    add_event(sim, &rx);
}

static struct ptp_node_io make_io(struct sim *sim, unsigned node)
{
    struct ptp_node_io io;
    struct sim_io_ctx *ctx = &sim->nodes[node].io_ctx;

    ctx->sim = sim;
    ctx->node = node;
    io.ctx = ctx;
    io.send = node_send;
    io.step_clock = node_step_clock;
    io.adjust_freq = node_adjust_freq;
    return io;
}

static void reset_node(struct sim *sim, unsigned node)
{
    struct ptp_node_config config;
    static const uint8_t base_mac[SIM_NODES][6] = {
        { 0x02, 0, 0, 0, 0, 0x01 },
        { 0x02, 0, 0, 0, 0, 0x02 },
        { 0x02, 0, 0, 0, 0, 0x03 },
    };
    memset(&config, 0, sizeof(config));
    config.own_clock = ptp_clock_id_from_mac(base_mac[node]);
    config.priority = priority_cfg[node];
    for (unsigned p = 0; p < 2u; p++) {
        config.enabled[p] = enabled_cfg[node][p];
        config.port_number[p] = (uint16_t)(p + 1u);
        config.mac[p][0] = 0x02;
        config.mac[p][1] = 0;
        config.mac[p][2] = 0;
        config.mac[p][3] = 0;
        config.mac[p][4] = (uint8_t)(node + 1u);
        config.mac[p][5] = (uint8_t)(p + 1u);
    }
    struct ptp_node_io io = make_io(sim, node);
    ptp_node_init(&sim->nodes[node].node, &config, &io, sim->now);
}

static void sim_init(struct sim *sim)
{
    memset(sim, 0, sizeof(*sim));
    sim->now = 0;
    for (unsigned i = 0; i < SIM_NODES; i++) {
        sim->nodes[i].drift_ppb = drift_cfg[i];
        sim->nodes[i].initial_offset_ns = initial_offset_cfg[i];
        sim->nodes[i].offset_scaled = initial_offset_cfg[i] * NS_PER_SCALED;
        sim->nodes[i].adj_ppb = 0;
        sim->nodes[i].last_update = 0;
        reset_node(sim, i);
    }
}

static void sim_advance_to(struct sim *sim, uint64_t next)
{
    for (unsigned i = 0; i < SIM_NODES; i++) {
        struct sim_node *n = &sim->nodes[i];
        uint64_t dt = next - n->last_update;
        if (n->down == 0) {
            int64_t rate = n->drift_ppb + n->adj_ppb;
            n->offset_scaled += rate * (int64_t)dt / 1000000LL;
        }
        n->last_update = next;
    }
    sim->now = next;
}

static void process_event(struct sim *sim, struct sim_event *event)
{
    struct sim_node *n = &sim->nodes[event->node];

    if (n->down != 0) {
        return;
    }
    if (event->kind == EV_TX_DONE) {
        ptp_node_tx_complete(&n->node, event->tag, local_time(sim, event->node), sim->now);
        return;
    }
    if (sim->link_down[event->link] != 0) {
        return;
    }
    ptp_node_receive(&n->node, event->port, sim->now, local_time(sim, event->node),
                     event->frame, event->len);
}

static void sim_run_until(struct sim *sim, uint64_t end)
{
    sim->end = end;
    for (unsigned guard = 0; guard < 2000000u; guard++) {
        int acted = 0;
        for (unsigned i = 0; i < SIM_NODES; i++) {
            if (sim->nodes[i].down != 0) {
                continue;
            }
            if (ptp_node_next_deadline(&sim->nodes[i].node) <= sim->now) {
                ptp_node_tick(&sim->nodes[i].node, sim->now);
                acted = 1;
            }
        }
        for (;;) {
            size_t found = sim->event_count;
            for (size_t i = 0; i < sim->event_count; i++) {
                if (sim->events[i].time == sim->now) {
                    found = i;
                    break;
                }
            }
            if (found == sim->event_count) {
                break;
            }
            struct sim_event event = sim->events[found];
            sim->events[found] = sim->events[sim->event_count - 1u];
            sim->event_count--;
            process_event(sim, &event);
            acted = 1;
        }
        if (acted != 0) {
            continue;
        }
        if (sim->now >= end) {
            return;
        }
        uint64_t next = end;
        for (size_t i = 0; i < sim->event_count; i++) {
            if (sim->events[i].time < next) {
                next = sim->events[i].time;
            }
        }
        for (unsigned i = 0; i < SIM_NODES; i++) {
            if (sim->nodes[i].down != 0) {
                continue;
            }
            uint64_t deadline = ptp_node_next_deadline(&sim->nodes[i].node);
            if (deadline < next) {
                next = deadline;
            }
        }
        check(next > sim->now, "virtual time did not advance");
        sim_advance_to(sim, next);
    }
    (void)fprintf(stderr, "simulation guard expired\n");
    exit(1);
}

static void sim_fail_node(struct sim *sim, unsigned node)
{
    sim->nodes[node].down = 1;
}

static void sim_recover_node(struct sim *sim, unsigned node)
{
    struct sim_node *n = &sim->nodes[node];

    n->down = 0;
    n->adj_ppb = 0;
    n->drift_ppb = drift_cfg[node];
    n->offset_scaled = n->initial_offset_ns * NS_PER_SCALED;
    reset_node(sim, node);
}

static void test_normal_sync(void)
{
    struct sim sim;

    sim_init(&sim);
    sim_run_until(&sim, 10000000000ULL);
    check(sim.failures == 0, "no sends on passive ports");
    check(sim.nodes[0].node.selection.is_grandmaster == 1, "A is grandmaster");
    check(sim.nodes[1].node.selection.is_grandmaster == 0, "B is slave");
    check(sim.nodes[1].node.selection.slave_port == 1, "B slave port faces A");
    check(sim.nodes[1].node.locked == 1, "B locked");
    check(sim.nodes[2].node.selection.is_grandmaster == 0, "C is slave");
    check(sim.nodes[2].node.selection.slave_port == 1, "C slave port faces B");
    check(sim.nodes[2].node.locked == 1, "C locked");
    int64_t off_b = offset_between(&sim, 1, 0);
    int64_t off_c = offset_between(&sim, 2, 0);
    (void)printf("normal: B-A=%lld ns C-A=%lld ns events_max=%u\n", (long long)off_b,
                 (long long)off_c, sim.max_events);
    check(off_b > -100 && off_b < 100, "B within 100 ns of A");
    check(off_c > -300 && off_c < 300, "C within 300 ns of A");
}

static void test_gm_failure_and_recovery(void)
{
    struct sim sim;

    sim_init(&sim);
    sim_run_until(&sim, 5000000000ULL);
    sim_fail_node(&sim, 0);
    sim_run_until(&sim, 6000000000ULL);
    check(sim.nodes[1].node.selection.is_grandmaster == 1, "B promoted after A loss");
    check(sim.nodes[2].node.selection.is_grandmaster == 0, "C still slave of B");
    check(sim.nodes[2].node.master_sender.clock.bytes[7] ==
              sim.nodes[1].node.config.own_clock.bytes[7],
          "C follows B as grandmaster");
    int64_t c_b = offset_between(&sim, 2, 1);
    (void)printf("A failed: C-B=%lld ns\n", (long long)c_b);
    check(c_b > -200 && c_b < 200, "C follows B within 200 ns");
    check(sim.nodes[1].node.locked == 0, "promoted master is not locked");

    sim_recover_node(&sim, 0);
    sim_run_until(&sim, 12000000000ULL);
    check(sim.nodes[0].node.selection.is_grandmaster == 1, "A grandmaster after reboot");
    check(sim.nodes[1].node.selection.is_grandmaster == 0, "B demoted after A returns");
    check(sim.nodes[1].node.selection.slave_port == 1, "B slave faces A again");
    check(sim.nodes[2].node.selection.is_grandmaster == 0, "C slave after A returns");
    int64_t off_b = offset_between(&sim, 1, 0);
    int64_t off_c = offset_between(&sim, 2, 0);
    (void)printf("A recovered: B-A=%lld ns C-A=%lld ns\n", (long long)off_b,
                 (long long)off_c);
    check(off_b > -100 && off_b < 100, "B resynced to A");
    check(off_c > -300 && off_c < 300, "C resynced to A");
}

static void test_intermediate_failure_and_recovery(void)
{
    struct sim sim;

    sim_init(&sim);
    sim_run_until(&sim, 5000000000ULL);
    sim_fail_node(&sim, 1);
    sim_run_until(&sim, 6000000000ULL);
    check(sim.nodes[0].node.selection.is_grandmaster == 1, "A remains grandmaster");
    check(sim.nodes[2].node.selection.is_grandmaster == 1, "C promotes when isolated");
    check(sim.nodes[2].node.locked == 0, "isolated C is not locked");
    sim_recover_node(&sim, 1);
    sim_run_until(&sim, 12000000000ULL);
    check(sim.nodes[1].node.selection.is_grandmaster == 0, "B rejoins as slave");
    check(sim.nodes[2].node.selection.is_grandmaster == 0, "C rejoins as slave");
    int64_t off_b = offset_between(&sim, 1, 0);
    int64_t off_c = offset_between(&sim, 2, 0);
    (void)printf("B recovered: B-A=%lld ns C-A=%lld ns\n", (long long)off_b,
                 (long long)off_c);
    check(off_b > -100 && off_b < 100, "B resynced through reboot");
    check(off_c > -300 && off_c < 300, "C resynced through B reboot");
}

static void test_link_cut_and_restore(void)
{
    struct sim sim;

    sim_init(&sim);
    sim_run_until(&sim, 5000000000ULL);
    sim.link_down[1] = 1;
    sim_run_until(&sim, 6000000000ULL);
    check(sim.nodes[0].node.selection.is_grandmaster == 1, "A master after B-C cut");
    check(sim.nodes[1].node.selection.is_grandmaster == 0, "B keeps A after B-C cut");
    check(sim.nodes[2].node.selection.is_grandmaster == 1, "C promotes after B-C cut");
    sim.link_down[1] = 0;
    sim_run_until(&sim, 12000000000ULL);
    check(sim.nodes[1].node.selection.is_grandmaster == 0, "B follows A after restore");
    check(sim.nodes[2].node.selection.is_grandmaster == 0, "C demotes after restore");
    int64_t off_b = offset_between(&sim, 1, 0);
    int64_t off_c = offset_between(&sim, 2, 0);
    (void)printf("link restored: B-A=%lld ns C-A=%lld ns\n", (long long)off_b,
                 (long long)off_c);
    check(off_b > -100 && off_b < 100, "B synced after link restore");
    check(off_c > -300 && off_c < 300, "C synced after link restore");
}

int main(void)
{
    test_normal_sync();
    test_gm_failure_and_recovery();
    test_intermediate_failure_and_recovery();
    test_link_cut_and_restore();
    (void)printf("node simulation tests passed\n");
    return 0;
}
