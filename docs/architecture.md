# Architecture

## Deterministic virtual time

The manager runs vCPUs round-robin for one KVM exit at a time. Virtual time is frozen while any vCPU is runnable. When all active vCPUs are blocked, the manager processes events due at the current time and otherwise jumps to the earliest event or requested checkpoint.

Guests have no host-clock access. They read their simulated local clock through MMIO and block with an absolute local-clock deadline. The manager translates that deadline into virtual time using the node's current rate (`1 + (drift + trim) / 1e9`). Link arrivals and TX completions wake blocked guests before their timers when applicable.

Events are kept in a min-heap ordered by `(virtual_time, insertion_sequence)`.

## Clock model

Each node has a simulated clock with a fixed drift, guest-controlled frequency trim, offset, and piecewise-linear reference time. Local time is computed lazily at the current virtual time, using 128-bit intermediate products in the manager. A frozen failed node returns its frozen local time.

- TX timestamp: sender's local clock at the start of transmission on the wire.
- RX timestamp: receiver's local clock at the scheduled arrival time.
- A frame occupies its directional link for 1 us and arrives 4 us after transmission starts. Each direction has an independent FIFO usage schedule.
- This makes timestamps depend only on the network simulation, not host scheduling or guest instruction execution time.

## Virtual packet device

MMIO begins at guest physical address `0xF0000000`. All accesses are 32-bit.

Global registers:

| Offset | Access | Purpose |
|---|---|---|
| 0x000 | write | log byte |
| 0x004 | write | request shutdown |
| 0x008/0x00c | read | local time low/high |
| 0x010/0x014 | write | wait deadline low/high; high write blocks the vCPU |
| 0x018 | read | coverage capacity |
| 0x01c | write | coverage data word |
| 0x020 | write | coverage exact byte length / complete |
| 0x024/0x028 | write | signed clock step low/high |
| 0x02c | write | signed frequency trim in ppb |
| 0x030 | read | bit 0 requests shutdown |

Port regions start at `0x100` (port 0) and `0x200` (port 1), each with:

| Offset | Access | Purpose |
|---|---|---|
| 0x00 | write | TX frame length (starts staging) |
| 0x04/0x08 | write | TX tag low/high |
| 0x0c | write | TX frame data word; final word enqueues the frame |
| 0x10 | read | completed TX count |
| 0x14-0x20 | read | head completion tag/timestamp low/high |
| 0x24 | write | pop head completion |
| 0x28 | read | RX frame available |
| 0x2c/0x30 | read | head RX timestamp low/high |
| 0x34 | read | head RX length |
| 0x38 | read | next RX data word; automatically pops after the last word |

Frames are copied between guest and manager; there are no shared descriptor rings. PTP frames are at most 68 bytes. The manager device limit is 128 bytes.

TX completion records are queued per port, including for frames whose tag is zero. Guests pop all completions; only nonzero tags are passed to the node core (Sync and Delay_Req need egress timestamps).

## Guest runtime loop

1. Check CTRL; on shutdown request transfer coverage and shut down.
2. Read local time.
3. Tick the PTP node.
4. Drain TX completions and RX frames.
5. Tick again to act on state changes.
6. Wait until the earliest node deadline, capped at 100 ms, or 1 ns in the future if necessary.

The guest never polls without an MMIO exit for stop, completion count, RX availability, and time. This is acceptable because virtual time is frozen while it runs and does not depend on host speed.

## Manager API

Defined in `src/manager/manager.h`:

- create/destroy the three-node scenario from a guest ELF;
- run virtual time to a checkpoint;
- request clean stop and coverage collection;
- fail/recover nodes (cold restart on recovery);
- cut/restore links;
- query true local time, link frame counts, guest coverage bytes, and guest logs.

Tests are linked against one shared manager library, so coverage profiles from multiple test processes all describe the same binary.

## Guest boot

- Manager loads an x86-64 ELF64 executable into private RAM.
- Identity page tables cover 4 GiB with 2 MiB pages, including the MMIO page mapped by its PDE but not backed by a KVM memory slot.
- KVM CPUID is installed before long-mode state, required by current KVM.
- vCPU enters directly in 64-bit mode at `guest_main` with a SysV-compatible stack and boot-info pointer in RDI. No assembly boot stub is used.
- Boot info contains node ID, priority, enabled ports, port numbers, clock identity, MAC addresses, and RAM size.

## Coverage collection

- Core and manager shared libraries: Clang source-based coverage via the `coverage-mcdc` Bazel configuration. Unit tests link dynamically to the same shared library used by KVM tests so profiles merge per unit.
- Guest runtime: instrumented `guest.c` and core compiled with Clang coverage + MC/DC into `guest_cov.elf`. `cov_runtime.c` and `guest_halt.c` are compiled without instrumentation; the coverage writer emits the subset of LLVM raw profile format used here (header, data, counters, bitmap bytes, names) into a static buffer and transfers it through coverage MMIO at shutdown.
- The bitmaps (`__llvm_prf_bits`) are required with MC/DC and must be included after counters with format padding.
- The manager only stores transferred bytes; the integration test writes `.profraw` files when `PTP_COV_DIR` is set.
- Manager-only test hooks: a deterministic fault countdown wraps open/fstat/read/malloc/calloc/ioctl/mmap for failure-path coverage, and a fake `kvm_run` lets unit tests choose exit reasons without real guest execution. These hooks are in `manager.c` and are themselves covered; KVM tests run the same functions without injection.
- The C runner `tools/mcdc/run_coverage.c` builds coverage targets, rejects builds containing Clang's unsupported-MC/DC warning, executes tests, merges profiles, and invokes the gate.
