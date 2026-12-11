## 1. Prior evidence and baseline

- [x] 1.1 Record P1 baseline and accepted evidence; independently assess source boundaries, contracts, build reproducibility, and the previous resource observations.
- [x] 1.2 Add an optimized Windows Release configure/build/test preset and verify its compiler flags.
- [x] 1.3 Add and run the targeted B580 CBR fallback soak; record measured results and limits without treating it as proof of zero leaks.
- [x] 1.4 Document the P1.1 direction update, authorization boundary, and decision to pursue engineering improvements rather than gate all changes on full-system performance testing.

## 2. Engineering quality improvements

- [x] 2.1 Register deterministic Python verifier tests with CTest when a Python interpreter is available, and execute them with optimization enabled so required checks cannot rely on removable `assert` statements.
- [x] 2.2 Remove the redundant explicit `Close()` call at the OBS destroy boundary and delegate teardown to `unique_ptr::reset()`/the `VplEncoder` destructor. Preserve the existing destructor-owned, non-throwing cleanup semantics.
- [x] 2.3 Run the real-libobs host in the Portable binary directory. Report video initialization errors and stop on setup failure. The earlier failure did not recur; its original cause remains undetermined.
- [x] 2.4 Run the Release build, registered tests, strict OpenSpec validation, and relevant isolated regression checks; update evidence and report assertions against actual observations.

- [x] 2.5 Represent busy slots by their accepted sync point. Restrict packet synchronization to the FIFO head and verify decode order, BUSY handling, and failure cleanup.

- [x] 2.6 Measure mapped NV12 row/plane copies on both adapters, check OBS readback and packet delivery, and record the production-path decision in research section 11.
- [x] 2.7 Separate media decoding from live OBS measurements and verify Release, host, recording and replay outputs; report render and encoding lag independently.
- [x] 2.8 Build and validate an isolated OBS raw-video diagnostic, then compare capture-only and empty raw delivery under full Time Spy. Record workload-aligned FPS, render skips, readback profiler tails, and the resulting investigation priority in research section 07.

## Current direction and next decision (2026-12-11)

The completed items above describe P1.1 engineering work and diagnostics, not actual-use or product architecture acceptance. [Design — current maintainer direction](design.md) and [AGENTS.md](../../../AGENTS.md) supersede the previous raw-first/closeout plan.

- [ ] Reassess the architecture against the product intent; establish the evidence and propose a normal same-adapter texture implementation and comparison baseline, with a coherent path to cross-adapter delivery. Present major tradeoffs and a bounded implementation/validation proposal for maintainer agreement. This is a design decision task only, not authorization to implement a new production path.
- Preserve [report 07](../../../docs/research/07-timespy-replay-pilot.md), completed functional evidence, and [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3). No routine archive/merge, codec expansion, or repeated full matrix. Follow-up architecture work belongs in the appropriately scoped reviewed Change; do not pre-create a mandatory task matrix.
