/*
 * Freestanding PTP guest runtime.
 *
 * Polls the simple MMIO packet device, drives the portable PTP node, and
 * waits for either a link event or its next protocol deadline using the
 * manager's deterministic virtual time.
 */
#include "../platform/boot.h"
#include "../ptp/ptp_node.h"

#include <stdint.h>

#define WAIT_SLICE_NS 100000000ULL
#define FRAME_BUFFER_SIZE 128u

static volatile uint32_t *dev_reg(uint32_t offset)
{
    return (volatile uint32_t *)(uintptr_t)(PTP_DEV_BASE + (uint64_t)offset);
}

void guest_mmio_write(uint32_t offset, uint32_t value)
{
    *dev_reg(offset) = value;
}

uint32_t guest_mmio_read(uint32_t offset)
{
    return *dev_reg(offset);
}

static uint32_t port_mmio_read(unsigned port, uint32_t reg)
{
    return guest_mmio_read(PTP_PORT_REGION_BASE + port * PTP_PORT_REGION_SIZE + reg);
}

static void port_mmio_write(unsigned port, uint32_t reg, uint32_t value)
{
    guest_mmio_write(PTP_PORT_REGION_BASE + port * PTP_PORT_REGION_SIZE + reg, value);
}

static uint64_t read_time_ns(void)
{
    uint32_t lo = guest_mmio_read(PTP_REG_TIME_LO);
    uint32_t hi = guest_mmio_read(PTP_REG_TIME_HI);
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static void write_step_ns(int64_t delta)
{
    uint64_t raw = (uint64_t)delta;
    guest_mmio_write(PTP_REG_STEP_LO, (uint32_t)raw);
    guest_mmio_write(PTP_REG_STEP_HI, (uint32_t)(raw >> 32));
}

static void wait_until_ns(uint64_t deadline)
{
    guest_mmio_write(PTP_REG_WAIT_LO, (uint32_t)deadline);
    guest_mmio_write(PTP_REG_WAIT_HI, (uint32_t)(deadline >> 32));
}

static void log_text(const char *text)
{
    while (*text != '\0') {
        guest_mmio_write(PTP_REG_LOG, (uint32_t)(unsigned char)*text);
        text++;
    }
}

static void log_node_ready(uint64_t node_id)
{
    log_text("node ");
    /* The manager only creates nodes 0..2. */
    guest_mmio_write(PTP_REG_LOG, (uint32_t)('0' + node_id));
    log_text(" ready\n");
}

#ifdef PTP_COVERAGE
void guest_cov_emit(void);
#endif
__attribute__((noreturn)) void guest_halt(void);

struct guest_state {
    struct ptp_node node;
    struct ptp_boot_info info;
};

static struct guest_state state;

static void guest_send(void *ctx, unsigned port, const uint8_t *frame, size_t len,
                       uint64_t tag)
{
    (void)ctx;
    port_mmio_write(port, PTP_PREG_TX_BEGIN, (uint32_t)len);
    port_mmio_write(port, PTP_PREG_TX_TAG_LO, (uint32_t)tag);
    port_mmio_write(port, PTP_PREG_TX_TAG_HI, (uint32_t)(tag >> 32));
    /* The wire encoder only emits 60- or 68-byte frames, both multiples of 4. */
    for (size_t pos = 0; pos < len; pos += 4u) {
        uint32_t word = (uint32_t)frame[pos] | ((uint32_t)frame[pos + 1u] << 8) |
                        ((uint32_t)frame[pos + 2u] << 16) |
                        ((uint32_t)frame[pos + 3u] << 24);
        port_mmio_write(port, PTP_PREG_TX_DATA, word);
    }
}

static void guest_step_clock(void *ctx, int64_t delta_ns)
{
    (void)ctx;
    write_step_ns(delta_ns);
}

static void guest_adjust_freq(void *ctx, int32_t ppb)
{
    (void)ctx;
    guest_mmio_write(PTP_REG_FREQ_ADJ, (uint32_t)ppb);
}

static void drain_tx_completions(struct ptp_node *node, int64_t now_ns)
{
    for (unsigned port = 0; port < PTP_PORT_COUNT_DEV; port++) {
        if (node->config.enabled[port] == 0u) {
            continue;
        }
        uint32_t count = port_mmio_read(port, PTP_PREG_TX_DONE_COUNT);
        while (count > 0u) {
            uint32_t tag_lo = port_mmio_read(port, PTP_PREG_TX_DONE_TAG_LO);
            uint32_t tag_hi = port_mmio_read(port, PTP_PREG_TX_DONE_TAG_HI);
            uint32_t ts_lo = port_mmio_read(port, PTP_PREG_TX_DONE_TS_LO);
            uint32_t ts_hi = port_mmio_read(port, PTP_PREG_TX_DONE_TS_HI);
            port_mmio_write(port, PTP_PREG_TX_DONE_POP, 1u);
            uint64_t tag = ((uint64_t)tag_hi << 32) | (uint64_t)tag_lo;
            int64_t ts = (int64_t)(((uint64_t)ts_hi << 32) | (uint64_t)ts_lo);
            if (tag != 0u) {
                ptp_node_tx_complete(node, tag, ts, (uint64_t)now_ns);
            }
            count--;
        }
    }
}

static void drain_rx(struct ptp_node *node, uint64_t now_ns)
{
    /* The manager device never delivers frames larger than
     * FRAME_BUFFER_SIZE. Four extra bytes let the last word be unpacked
     * without a per-byte bounds branch. */
    uint8_t buffer[FRAME_BUFFER_SIZE + 4u];

    for (unsigned port = 0; port < PTP_PORT_COUNT_DEV; port++) {
        if (node->config.enabled[port] == 0u) {
            continue;
        }
        while (port_mmio_read(port, PTP_PREG_RX_AVAILABLE) != 0u) {
            uint32_t ts_lo = port_mmio_read(port, PTP_PREG_RX_TS_LO);
            uint32_t ts_hi = port_mmio_read(port, PTP_PREG_RX_TS_HI);
            uint32_t len = port_mmio_read(port, PTP_PREG_RX_LEN);
            int64_t ts = (int64_t)(((uint64_t)ts_hi << 32) | (uint64_t)ts_lo);
            uint32_t words = (len + 3u) / 4u;
            uint32_t pos = 0;
            for (uint32_t i = 0; i < words; i++) {
                uint32_t word = port_mmio_read(port, PTP_PREG_RX_DATA);
                for (unsigned j = 0; j < 4u; j++) {
                    buffer[pos++] = (uint8_t)(word >> (j * 8u));
                }
            }
            ptp_node_receive(node, port, now_ns, ts, buffer, len);
        }
    }
}

__attribute__((noreturn)) void guest_main(const struct ptp_boot_info *info)
{
    struct ptp_node_config config;
    struct ptp_node_io io;

    state.info = *info;
    for (unsigned i = 0; i < 8u; i++) {
        config.own_clock.bytes[i] = info->clock_id[i];
    }
    config.priority = (uint8_t)info->priority;
    for (unsigned p = 0; p < PTP_PORT_COUNT_DEV; p++) {
        config.enabled[p] = (uint8_t)((info->enabled_mask >> p) & 1u);
        config.port_number[p] = (uint16_t)info->port_number[p];
        for (unsigned i = 0; i < 6u; i++) {
            config.mac[p][i] = info->mac[p][i];
        }
    }
    io.ctx = &state;
    io.send = guest_send;
    io.step_clock = guest_step_clock;
    io.adjust_freq = guest_adjust_freq;

    uint64_t now = read_time_ns();
    ptp_node_init(&state.node, &config, &io, now);
    log_node_ready(info->node_id);

    for (;;) {
        if (guest_mmio_read(PTP_REG_CTRL) != 0u) {
            break;
        }
        now = read_time_ns();
        ptp_node_tick(&state.node, now);
        drain_tx_completions(&state.node, (int64_t)now);
        drain_rx(&state.node, now);
        ptp_node_tick(&state.node, now);

        uint64_t deadline = ptp_node_next_deadline(&state.node);
        uint64_t latest = now + WAIT_SLICE_NS;
        if (deadline > latest) {
            deadline = latest;
        }
        wait_until_ns(deadline);
    }

#ifdef PTP_COVERAGE
    guest_cov_emit();
#endif
    guest_mmio_write(PTP_REG_SHUTDOWN, 1u);
    guest_halt();
}
