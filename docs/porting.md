# Bare-metal porting requirements

This document defines the interface between the portable PTP core and a platform, the minimum requirements for a bare-metal port, and a suggested board-support API for Ethernet network peripherals.

There is no TCP/IP stack or generic NIC driver layer. The PTP core exchanges raw Ethernet frames directly with the platform adapter.

## 1. Core-facing API (existing)

The portable core is the five files under `src/ptp/`:

- `ptp_math.c`
- `ptp_node.c`
- `ptp_select.c`
- `ptp_servo.c`
- `ptp_wire.c`

They use no libc, heap allocation, or floating point.

The platform supplies these callbacks through `struct ptp_node_io` in `src/ptp/ptp_node.h`:

```c
struct ptp_node_io {
    void *ctx;

    /* Queue one complete Ethernet frame for transmission on a logical port.
     * `tag` is opaque to the driver: store it with the TX descriptor and
     * return it with the egress timestamp when transmission completes. */
    void (*send)(void *ctx, unsigned port, const uint8_t *frame, size_t len,
                 uint64_t tag);

    /* Apply a signed step to the local clock, in nanoseconds. */
    void (*step_clock)(void *ctx, int64_t delta_ns);

    /* Apply the total frequency trim, in ppb (not an incremental delta). */
    void (*adjust_freq)(void *ctx, int32_t ppb);
};
```

The platform drives the core through these functions:

```c
void ptp_node_init(struct ptp_node *node,
                   const struct ptp_node_config *config,
                   const struct ptp_node_io *io,
                   uint64_t now);

void ptp_node_tick(struct ptp_node *node, uint64_t now);

void ptp_node_receive(struct ptp_node *node, unsigned port, uint64_t now,
                      int64_t rx_ts_ns,
                      const uint8_t *frame, size_t frame_len);

void ptp_node_tx_complete(struct ptp_node *node, uint64_t tag,
                          int64_t tx_ts_ns, uint64_t now);

uint64_t ptp_node_next_deadline(const struct ptp_node *node);
```

Call directions:

- **Core to platform:** `send`, `step_clock`, `adjust_freq`.
- **Platform to core:** `ptp_node_receive`, `ptp_node_tx_complete`, and `ptp_node_tick`.

All times are nanoseconds of the node's single disciplined local clock. `now`, `rx_ts_ns`, and `tx_ts_ns` must come from the same clock.

### Frame contract

Frames are Ethernet II frames at the MAC service boundary:

- Start at the destination MAC and end at the last payload or padding byte.
- Do not include preamble, SFD, or FCS. The NIC adds and checks FCS; strip FCS from RX buffers if DMA includes it.
- PTP frames are 60 or 68 bytes including Ethernet padding.
- Untagged, multicast destination `01:1b:19:00:00:00`, EtherType `0x88f7`, no IP or UDP.
- `send` must copy the frame before returning because the core's buffer is transient.
- RX buffers must contain at least 60 bytes; hardware must preserve Ethernet padding or the adapter must supply it.

### Tag and timestamp requirements

- `Sync` and `Delay_Req` are sent with nonzero tags.
- The core does not need the egress timestamp at send time. The platform must return it later through `ptp_node_tx_complete` with the same tag and the timestamp captured at the wire reference point.
- That completion causes the core to emit the two-step `Follow_Up`, so the NIC timestamp must become available asynchronously.
- `Announce`, `Follow_Up`, and `Delay_Resp` use tag `0`. Their completions do not need to be reported to the core, only reclaimed by the driver.
- At most one tagged transmission is normally outstanding per port, but untagged transmissions can still need TX descriptors.

### Configuration and topology requirements

`struct ptp_node_config` supplies:

- the two logical port numbers and MAC addresses;
- which logical ports are enabled;
- the node's clock identity and priority.

The core has no concept of a switch or bridge. It sends and receives on individual logical Ethernet ports. For the current ring profile, the passive port must remain disabled or must not be connected to the core.

## 2. Current platform-specific code

`src/guest/guest.c` is the platform adapter for the virtual machine. It implements:

- `guest_send`: writes a frame into the manager's MMIO packet device;
- `guest_step_clock` and `guest_adjust_freq`: write clock-control MMIO registers;
- the polling loop: tick, drain TX completions, drain RX, tick, wait;
- `drain_tx_completions` calling `ptp_node_tx_complete`;
- `drain_rx` calling `ptp_node_receive`.

The manager's MMIO device is simulator-only and must not be carried to hardware. On a bare-metal port, replace `src/guest/` with a board BSP and platform glue that implements the contracts above. `src/manager/*`, the guest linker script, coverage runtime, and simulator hooks are not target components.

## 3. Required board-support interface (to implement)

A bare-metal port shall provide the following capabilities, expressed here as a suggested BSP API:

```c
/* Network ports, logical port indices 0 and 1. */
int  bsp_net_init(unsigned port);

/* Queue a raw Ethernet frame. The tag is returned with the egress
 * timestamp. Must copy the frame before returning. */
int  bsp_net_tx(unsigned port, const uint8_t *frame, size_t len,
                uint64_t tag);

/* Pop one received frame and its local-clock arrival timestamp.
 * Returns 1 when a frame was returned, 0 when the queue is empty. */
int  bsp_net_rx_pop(unsigned port, uint8_t *buf, size_t cap,
                    size_t *len, int64_t *rx_ts_ns);

/* Pop one TX completion that has a hardware egress timestamp available.
 * Returns 1 when an entry was returned, 0 when none are ready. */
int  bsp_net_tx_done_pop(unsigned port, uint64_t *tag,
                         int64_t *tx_ts_ns);

/* Disciplined local clock. */
uint64_t bsp_clock_now_ns(void);
void     bsp_clock_step_ns(int64_t delta_ns);
void     bsp_clock_trim_ppb(int32_t total_ppb);

/* Arm a wakeup for an absolute local-clock deadline. RX/TX-completion
 * interrupts should also wake the main loop. */
void bsp_timer_arm(uint64_t deadline_ns);
```

The glue from this BSP to the core is:

```c
static void io_send(void *ctx, unsigned port, const uint8_t *frame,
                    size_t len, uint64_t tag)
{
    (void)ctx;
    bsp_net_tx(port, frame, len, tag);
}

static void io_step(void *ctx, int64_t delta_ns)
{
    (void)ctx;
    bsp_clock_step_ns(delta_ns);
}

static void io_trim(void *ctx, int32_t ppb)
{
    (void)ctx;
    bsp_clock_trim_ppb(ppb);
}
```

The main loop uses the same shape as the current guest loop:

```c
for (;;) {
    uint64_t now = bsp_clock_now_ns();
    ptp_node_tick(&node, now);

    for (unsigned port = 0; port < 2; port++) {
        uint64_t tag;
        int64_t tx_ts;

        while (bsp_net_tx_done_pop(port, &tag, &tx_ts) != 0) {
            ptp_node_tx_complete(&node, tag, tx_ts,
                                 bsp_clock_now_ns());
        }

        uint8_t frame[128];
        size_t len;
        int64_t rx_ts;

        while (bsp_net_rx_pop(port, frame, sizeof(frame),
                              &len, &rx_ts) != 0) {
            ptp_node_receive(&node, port, bsp_clock_now_ns(),
                             rx_ts, frame, len);
        }
    }

    ptp_node_tick(&node, bsp_clock_now_ns());
    uint64_t deadline = ptp_node_next_deadline(&node);
    if (deadline != UINT64_MAX) {
        bsp_timer_arm(deadline);
    }
    /* sleep/WFI until timer, RX, or TX-completion interrupt */
}
```

Interrupt handlers should normally capture timestamps, move frames between DMA rings and software queues, and wake the main loop. They must not call the PTP core concurrently with the main loop: the core is single-threaded and not reentrant.

## 4. Porting requirements and hazards

1. **One disciplined clock for timers and both timestamp directions.**  
   Hardware RX/TX timestamps must reflect the same clock adjusted by `step_clock` and `adjust_freq`. If the MAC has its own free-running timestamp counter, discipline that counter to the PTP clock or convert its timestamps using the current offset and rate. Otherwise the servo will measure an offset the NIC never applies.

2. **Timestamp reference point and latency.**  
   Timestamps must be taken at a consistent point for TX and RX. PHY and MAC latencies add asymmetry; either timestamp at the PHY/MDI reference plane or calibrate the fixed TX/RX latency difference. Without hardware timestamps, software capture near interrupts adds variable error and limits achievable accuracy.

3. **Clock stepping versus protocol deadlines.**  
   The core stores announce/sync deadlines in the same local-clock domain. A large backward `step_clock` can delay those timers until the clock catches up. On bare metal, either initialize clocks close to the master, keep stepping small, or separate the monotonic timer used for scheduling from the PTP clock used for timestamps in a future core revision.

4. **TX backpressure.**  
   `send` returns `void`; the core assumes every frame is accepted. A driver must reserve enough TX descriptors and reclaim completed untagged descriptors promptly, or the interface must be extended to return a busy status and make the core defer retransmission/timers.

5. **RX storage and lifetime.**  
   A received frame and its RX timestamp must remain valid until the main loop calls `ptp_node_receive`. That call decodes synchronously, so the driver can reuse the buffer afterward.

6. **Filtering and VLANs.**  
   The MAC should accept multicast `01:1b:19:00:00:00` and EtherType `0x88f7`, or run promiscuously during bring-up. Do not insert VLAN tags; the profile is explicitly untagged. The core validates frames and drops non-PTP traffic, but hardware filtering saves CPU and RX queue space.

7. **Two logical ports.**  
   Each hardware Ethernet MAC maps to one logical port index. The current profile has nodes with one or two active ports and no frame forwarding or bridging. Both ports share one PTP clock but have independent TX/RX timestamp and tag-delivery paths.

8. **Build integration.**  
   Port the five `src/ptp/*.c` files plus the new BSP and glue. Simulator components (`src/manager/*`, `src/guest/*` MMIO code, guest linker script, and coverage runtime) are not needed on target.

## 5. Verification and bring-up sequence

1. Implement and test the disciplined local clock and hardware timer.
2. Connect two boards back-to-back with one configured as master and one as slave.
3. Verify raw Sync, Follow_Up, Delay_Req, and Delay_Resp frames and hardware timestamps.
4. Verify synchronization lock and steady-state offset.
5. Add the second port and test the three-node ring and failover behavior.
6. Use the existing host unit tests and three-node simulation to validate protocol changes independently of the BSP.

The BSP functions in section 3 are a target-side interface specification; they are not yet extracted into a checked-in platform header. The virtual-machine equivalent is currently inlined in `src/guest/guest.c` against the manager's MMIO device.
