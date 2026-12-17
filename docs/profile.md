# Implemented protocol profile

This is a deliberately constrained PTP profile, not a claim of general IEEE 1588 conformance or interoperability.

## Wire format

- Ethernet II, untagged, destination `01:1b:19:00:00:00`, EtherType `0x88f7`.
- PTP minor version byte is `0x02`, domain 0, reserved header fields zero, logMessageInterval 0.
- Frames are transmitted at least 60 bytes and at most 68 bytes in this profile; frames shorter than 60 bytes, or longer than 128 bytes in the test device, are rejected or unsupported.
- Ethernet padding is zero on transmit and ignored on receive.
- Supported message types and exact PTP lengths:
  - `Sync` (0x0), 44 bytes, twoStep flag set, control 0.
  - `Delay_Req` (0x1), 44 bytes, flags zero, control 1.
  - `Follow_Up` (0x8), 44 bytes, flags zero, control 2, preciseOriginTimestamp at body offset 0.
  - `Delay_Resp` (0x9), 54 bytes, flags zero, control 3, receiveTimestamp at body offset 0, requestingPortIdentity at body offset 10.
  - `Announce` (0xB), 54 bytes, flags zero, control 5.
- `correctionField` is decoded and applied in E2E calculations. This profile's nodes always transmit zero.
- Timestamps are 48-bit seconds plus 32-bit nanoseconds. Locally accepted timestamps are limited to 4,000,000,000 seconds so all signed intermediate values fit in 64 bits.

## Constants

- Sync interval: 1 ms (1 kHz).
- Announce interval: 100 ms.
- Announce receipt timeout: 300 ms.
- Slave Sync timeout: 10 ms (ten missed Sync intervals).
- Delay_Req interval: 10 ms (100 Hz path-delay refresh).
- Local PTP clock identity is configured; port identities use the node clock identity and port number 1 or 2.
- Announce profile constants: currentUtcOffset 0, clockClass 248, clockAccuracy 0xFE, offsetScaledLogVariance 0xFFFF, priority2 128, timeSource 0xA0.
- Priority1 must be in 1..254.

## Topology

Physical ring:

- link 0: A port 0 — B port 1
- link 1: B port 0 — C port 1
- link 2: C port 0 — A port 1

Node configuration:

- A: priority 10, only port 0 enabled.
- B: priority 20, both ports enabled.
- C: priority 30, only port 1 enabled.

Thus link 2 (C port 0 — A port 1) is physically present but passive at both ends forever. Nodes never forward received Ethernet frames. Time is relayed by B acting as a boundary clock: it synchronizes to A and generates new Sync traffic toward C with its own timestamps and its own Delay_Resp service.

Initial offsets relative to virtual reference time: A 0 ns, B +500 us, C +900 us. Oscillator rates: A 0 ppb, B +100000 ppb, C -80000 ppb. These values are compiled into the manager scenario.

## Synchronization

- Masters send two-step Sync. The TX completion timestamp (local clock at start of wire transmission) is placed in Follow_Up.
- Slaves timestamp Sync at arrival, send Delay_Req at the configured interval while synchronization is valid, and compute path delay from Delay_Resp.
- Mean path delay: `((t2 - t1) + (t4 - t3)) / 2`, after applying correction fields to t1 and t4.
- Offset from master for each Follow_Up: `(t2 - t1) - meanPathDelay`, using the latest path-delay estimate. This updates the servo once per Sync interval.
- A slave accepts Sync, Follow_Up, and Delay_Resp only on its selected slave port from the port identity that sent the selected Announce.
- Masters answer Delay_Req on enabled master ports with a Delay_Resp carrying the receive timestamp and the requester's port identity.

## Servo

- Fixed sample period: 1 ms Sync updates (1 kHz).
- Continuous-time tuning: proportional gain 20 s^-1, integral gain 100 s^-2, damping ratio 1.0, natural frequency 10 rad/s.
- Startup/first sample after reset: if `|offset| > 1000 ns`, step the clock by `-offset` and set frequency trim to zero. Otherwise enter PI control immediately.
- Proportional term: `-20 * clamp(offset, ±200000) ppb` per update.
- Integral term: accumulate in Q16 ppb (`1/65536 ppb` units). Each update subtracts `(65536 / 10) * clamp(offset, ±200000)` Q16 ppb (0.1 ppb per ns per update). The accumulated integral is clamped to ±200000 ppb.
- Frequency output: `integral_q16 / 65536 - 20 * clamp(offset, ±200000)` ppb, clamped to ±200000 ppb.
- On selecting a different master or losing the slave role, acquisition state is cleared and, when entering the slave role, frequency trim is reset to zero. Becoming master does not step or retrim the clock.
- On 10 ms without a valid Follow_Up, the node clears synchronization/delay state and resets the servo filter, but leaves the clock's last frequency trim applied (holdover).

## Master selection

- Candidate rank: lower `priority1` wins; equal priority uses lexicographically lower 8-byte grandmaster clock identity.
- A node's own candidate has distance 0.
- Each enabled port stores at most one foreign record: advertised candidate, stepsRemoved, sender port identity, expiry = receipt time + 300 ms.
- A received Announce replaces that port's record if it is an Announce with stepsRemoved <= 0xFFFD. Records on disabled ports are ignored.
- Selection compares candidate rank, then smaller stepsRemoved, then lower port index. The node's own candidate wins ties.
- If the own candidate wins, the node is grandmaster and all enabled ports are master ports.
- Otherwise the winning port is the slave port and every other enabled port is a master port.
- Master ports advertise the selected candidate: stepsRemoved 0 when the node is grandmaster, otherwise selected stepsRemoved + 1. Announce is sent every 100 ms and immediately after a timing-relevant selection change.
- Receiving a better Announce on a master port causes immediate demotion. A failed/removed upstream record is expired by the tick path; if no better record remains, the node promotes to grandmaster.
- Any change of grandmaster flag, slave port, selected candidate, or selected master sender resets acquisition. Entering the slave role writes frequency trim zero. Master ports send an immediate Announce after any such change so downstream nodes learn the new grandmaster.

## Failure model

- Link failure: frames do not cross the failed link while it is down, including frames already in flight. The manager sends no link-status notification. Nodes detect failure only through missed Announce/Sync timeouts.
- Machine failure: the VM stops executing and its clock freezes. Recovery cold-restarts the guest with fresh RAM, fresh device state, its configured initial clock offset, and no residual servo state.
- No use is made of the passive link after a failure. Failover selects a master independently in each connected segment. Restoring an active link causes segments to reconverge on the best available candidate.
- Promotion never steps the clock. A recovered better master causes the worse master to demote and downstream nodes to reacquire.

## Explicit non-goals

Full BMCA, backup-link activation, loop breaking or rerouting, peer-delay, one-step clocks, transparent clocks, VLANs, multiple domains, unicast, management, authentication, TLVs, more than three nodes, dynamic priorities, interrupt-driven NICs, DMA/shared rings, and general interoperability.
