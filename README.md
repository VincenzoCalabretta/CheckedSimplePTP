# safe_ptp

A minimal PTPv2 implementation and failover testbed running in three bare-KVM guests on a virtual raw-Ethernet ring.

Everything executable is written in C17. Nix supplies the pinned tools, Bazel drives builds and tests, and LLVM source-based coverage with MC/DC is used for the coverage gate.

## Quick start

```sh
nix develop
bazel test //...
```

The KVM tests require x86_64 Linux with access to `/dev/kvm`. No QEMU, Linux guest, TAP device, host networking, or root privileges are used.

Current test groups:

- `//tests/unit/...` — protocol codec, clock math, servo, master selection, node edge cases, three-node host simulation with failover, and manager white-box/device/fault-injection tests.
- `//tests/integration:ring_sync_test` — three KVM guests; A synchronizes B, B synchronizes C, C–A stays silent.
- `//tests/integration:ring_failover_test` — grandmaster failure and reboot, intermediate-node failure and reboot, and active-link cut/restore.
- `//tests/integration:ring_failover_coverage_test` — the same failover scenarios using the coverage-instrumented guest ELF.
- `//tools/mcdc:gate_test` — tests for the C coverage gate.

Full coverage verification:

```sh
bazel run //tools/mcdc:coverage
```

This rebuilds with Clang MC/DC instrumentation, runs all measured suites, merges host and guest profiles, and enforces 100% function, region, line, branch, and MC/DC coverage for core, manager, and guest-runtime code. The workspace-root `coverage-latest` symlink is automatically repointed to each new run's output directory under `/tmp/safe_ptp_coverage_<pid>/`. A combined HTML report covering all measured units is generated at `coverage-latest/html/merged/index.html`; per-unit reports remain at `coverage-latest/html/{core,manager,guest}/index.html`. See `docs/verification.md` for the measured manifest and latest results.

## Implemented so far

- Manager using `/dev/kvm` directly: three vCPUs, guest memory, long-mode entry into a C function, no guest assembly.
- Deterministic virtual time: guests block with an MMIO wait; the manager advances only when all vCPUs are blocked and processes link/timer events in virtual time.
- Three-node physical ring represented by three point-to-point links. C–A is configured passive at both ends and never opens.
- Portable, freestanding PTP core:
  - PTPv2 over Ethernet II, EtherType `0x88F7`, untagged multicast.
  - Two-step Sync/Follow_Up and end-to-end Delay_Req/Delay_Resp.
  - High-rate timing profile: 1 ms Sync (1 kHz), 10 ms Delay_Req, 10 ms Sync timeout, 100 ms Announce, 300 ms Announce timeout.
  - Fixed-point PI clock servo (Q16 integral, tuned for 1 ms updates) with startup step, holdover, and frequency clamping.
  - Announce-based, deterministic best-master selection with receipt timeouts, promotion, demotion, and cold-restart recovery.
  - Boundary-clock forwarding by regenerating timing messages hop by hop.
- Simple event-driven MMIO packet device (no shared rings or DMA), raw wire capture counters, link and machine fault injection.
- Guest coverage transfer through MMIO using a small freestanding LLVM raw-profile writer and Clang MC/DC instrumentation.
- C coverage gate for `llvm-cov export` JSON, including function/region/branch/MC/DC checks.

## Coverage status

Complete. Every measured source file has 100% function, region, line, branch, and MC/DC coverage with no suppression markers:

- Core: 5 files, 957 / 957 lines covered, 392 / 392 branches, 25 / 25 MC/DC conditions.
- Manager: `manager.c`, 1,075 / 1,075 lines, 428 / 428 branches, 36 / 36 MC/DC conditions.
- Guest runtime: `guest.c`, 148 / 148 lines, 32 / 32 branches; no compound decisions.

Coverage is split by measured unit: core edge cases are exercised by dynamic-linked unit tests, manager logic by white-box/fault-injection unit tests plus KVM scenarios, and guest runtime by the KVM failover scenarios. The C runner (`tools/mcdc/run_coverage.c`) builds, runs, merges, gates, and fails on any missed metric or MC/DC expression exceeding four conditions. Details and evidence are in `docs/verification.md`.

## Layout

```text
flake.nix                     pinned Nix development shell
src/platform/                 guest boot ABI and MMIO register definitions
src/ptp/                      portable protocol core
src/guest/                    freestanding guest runtime and coverage writer
src/manager/                  KVM manager, virtual wire, clocks, faults, devices
tests/unit/                   host unit tests and node simulation
tests/integration/            real KVM ring tests
tools/mcdc/                   C coverage gate
tools/rules/guest.bzl         freestanding guest ELF build rule
docs/profile.md               implemented protocol profile
docs/architecture.md          manager/guest interfaces and time model
docs/verification.md          coverage policy and verification commands
```
