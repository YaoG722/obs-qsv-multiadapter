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

The completed items above describe P1.1 engineering work and diagnostics, not actual-use or product architecture acceptance. The new architecture reassessment is recorded in [research report 08](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/same-adapter/08-same-adapter-texture-architecture.md), [current Change proposal/design](proposal.md) and [AGENTS.md](../../../../AGENTS.md). The previous raw-first/closeout plan is superseded.

- [x] Reassess the architecture against product intent and source/hardware evidence. Recommend a same-adapter texture feasibility path, distinguish it from cross-adapter transport, compare real candidates, and define a bounded comparison baseline without locking production architecture.
- [x] Build and run an isolated same-adapter VPL native-surface probe on B580 and UHD 770. Check borrowed resource identity/format/LUID and unlocked state; compare no-flush, flush-only, and event-wait copy submission; encode and decode 48 changing frames in the expected pattern order. Record measured completion and internal-surface acquisition delays in research report 08.
- [x] Hand off the approved native-surface route and its real-callback acceptance criteria to the separate `same-adapter-texture-input` implementation Change. The probe baseline is `e2311b6`.
- Preserve [reports 03, 07 and 08](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/same-adapter/08-same-adapter-texture-architecture.md), P1/P1.1 evidence, and [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3). No routine archive/merge, codec expansion, or repeated full matrix. Production behavior changes require a reviewed implementation Change and maintainer agreement on the route.
