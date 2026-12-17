# Verification and coverage

## Policy

Every measured product source file must have 100% function, region, line, branch, and MC/DC coverage with Clang source-based coverage. There are no suppression markers. A file missing from the report is a failure, as is any duplicate entry.

### Measured units

| Unit | Instrumented artifact | Source manifest | Exercised by |
|---|---|---|---|
| Core | `libcore.so` (same freestanding-compatible core also compiled into guests) | `src/ptp/ptp_math.c`, `ptp_node.c`, `ptp_select.c`, `ptp_servo.c`, `ptp_wire.c` | Host unit tests, linked dynamically against one shared library |
| Manager | `libmanager.so` | `src/manager/manager.c` | Manager unit tests with fault injection plus KVM ring scenarios |
| Guest runtime | `guest_cov.elf` | `src/guest/guest.c` | KVM failover scenarios using the coverage-instrumented guest |

Core code also runs inside the guest ELF and contributes to real KVM integration, but its authoritative edge-case coverage is measured in the dedicated core unit binary. The guest-runtime gate covers `guest.c`; the core sources inside that ELF are not double-counted in the runtime manifest.

Uninstrumented support code is not part of the measured set:

- guest terminal halt helper (`guest_halt.c`) and raw-profile writer (`cov_runtime.c`);
- unit/integration tests, coverage runner, gate, and fixtures;
- linker script and build metadata;
- external LLVM runtime and libc.

No product decision was moved out of the measured set. Manager platform operations (KVM, mmap, file I/O, allocation) are covered through injectable test hooks in `manager.c`; the hooks and their branches are themselves covered.

## Running verification

```sh
nix develop
bazel test //...
bazel run //tools/mcdc:coverage
```

`bazel run //tools/mcdc:coverage`:

1. builds all coverage targets with `--config=coverage-mcdc`;
2. fails if the build log contains Clang's `unsupported MC/DC` warning (an expression exceeded the four-condition limit);
3. runs the core unit, manager unit, ring-sync, and ring-failover-coverage tests with unique profile paths;
4. merges host and guest `.profraw` files per measured unit using `llvm-profdata`;
5. exports per-file summaries with `llvm-cov export`;
6. runs the C gate in-process and exits nonzero on any missing metric.

Profiles and reports are kept under `/tmp/safe_ptp_coverage_<pid>/` for inspection. The workspace-root symlink `coverage-latest` is atomically repointed to the newest run each time the runner starts, including runs that later fail a test or gate.

```sh
ls -l coverage-latest
# inspect coverage-latest/core.json, manager.json, guest.json, *.profdata, profiles/
```

Each run also generates browseable HTML with source lines, branches, and MC/DC vectors:

```text
coverage-latest/html/merged/index.html   # one combined report for all measured units
coverage-latest/html/core/index.html     # unit-specific reports
coverage-latest/html/manager/index.html
coverage-latest/html/guest/index.html
```

The merged report is produced by merging `core.profdata`, `manager.profdata`, and `guest.profdata` into `all.profdata`, then running `llvm-cov show` with `libmanager.so`, `libcore.so`, and `guest_cov.elf` as objects. It lists all seven measured `.c` files once with combined totals.

## Verified result

Latest complete run:

```text
=== core coverage ===
src/ptp/ptp_math.c:   functions 4/4   regions 27/27   lines 41/41   branches 12/12   mcdc 0/0
src/ptp/ptp_node.c:   functions 29/29 regions 263/263 lines 411/411 branches 154/154 mcdc 2/2
src/ptp/ptp_select.c: functions 7/7   regions 66/66   lines 93/93   branches 38/38   mcdc 0/0
src/ptp/ptp_servo.c:  functions 4/4   regions 30/30   lines 45/45   branches 10/10   mcdc 0/0
src/ptp/ptp_wire.c:   functions 23/23 regions 353/353 lines 367/367 branches 178/178 mcdc 23/23

=== manager coverage ===
src/manager/manager.c: functions 61/61 regions 989/989 lines 1075/1075 branches 428/428 mcdc 36/36

=== guest coverage ===
src/guest/guest.c: functions 16/16 regions 95/95 lines 148/148 branches 32/32 mcdc 0/0

ALL COVERAGE GATES PASSED
```

Single-condition decisions have no MC/DC obligations in Clang and are enforced through branch coverage. MC/DC totals count individual conditions in compound decisions, all within the four-condition limit.

## What the tests cover

- **Protocol core:** exact wire encodings and rejections, timestamp/correction arithmetic, E2E equations, servo closed-loop convergence and clamps, selection ordering/tie-breaks/record expiry, state-machine rejection paths, three-node host simulation with grandmaster/intermediate/link failures and recovery.
- **Guest runtime:** KVM ring synchronization, grandmaster failure and cold reboot, intermediate node failure and cold reboot, active-link cut/restore, passive-link silence, coverage transfer and shutdown.
- **Manager:** device register reads/writes, completion/RX queues, event heap ordering and overflow, TX scheduling, wait translation/clamping, clock models, ELF validation and loading, link/node fault APIs, public API guards, fake KVM exit handling, and exhaustive syscall/KVM/mmap/allocation fault injection across manager creation/boot cleanup paths.
- **Coverage gate:** complete fixtures pass; missed branches, lines, regions, functions, missing files, duplicate entries, and malformed JSON fail.

## Coverage-driven design constraints kept in the code

- Boolean decisions stay at or below four conditions.
- Unreachable defensive branches were either removed or made testable through explicit faults; no `LCOV_EXCL` markers exist.
- Guest byte-packing loops rely on documented invariants (TX frames are multiples of four bytes; manager RX frames never exceed the 128-byte device limit), with padding space in the RX buffer to avoid unreachable per-byte guards.
- Manager test hooks (`mgr_test_set_fail_after`, fake KVM run injection, exposed internal functions) exist only to drive real error branches in the same shared library; normal KVM execution uses the same code paths.
