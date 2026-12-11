# Design

## Current research basis — 2026-12-11

The product is an efficient Intel multi-adapter hardware encoder, not a raw-only encoder and not a fix for historic Arc/HAGS overload. Follow [AGENTS.md §0](../../../../AGENTS.md). Existing P1 contracts describe the verified historical implementation; P1.1 engineering changes and experiments remain valid evidence. The raw-first priority and routine-closeout recommendation are superseded. See [architecture reassessment](../../../../docs/research/same-adapter/08-same-adapter-texture-architecture.md) and [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3).

**Current feasibility result, not a production decision:** an isolated probe on B580 and UHD 770 acquired internal VPL NV12 encode surfaces, verified their native D3D11 texture, dimensions, selected adapter LUID and unlocked state, then copied four repeating image patterns into them and encoded/decoded 48 frames. The no-explicit-Flush/no-host-wait path preserved the pattern order on both tested runtime/driver combinations. It avoids CPU raw readback, VPL WRITE Map and CPU frame copy while preserving the explicit VPL surface ownership boundary, and still performs one GPU copy. The API does not define a universal external-write fence for every driver, so this remains tested empirical behavior.

The probe also measured occasional `GetSurfaceForEncode` waits while encode work was in flight (up to 12.9 ms in the B580 short run, up to 2.9 ms on UHD 770). This is not a stable latency distribution, but it makes internal surface acquisition and its interaction with the production AsyncDepth/task policy a required implementation measurement. OBS keyed-mutex handoff and callback routing remain untested. Compare an owned/imported texture pool or a QSV-style pool only if the actual callback exhibits meaningful surface-acquisition delay. See [report 08, probe results](../../../../docs/research/same-adapter/08-same-adapter-texture-architecture.md).

**Validation logic:** (1) current official B580 texture QSV is the working reference with HAGS on; (2) implement the smallest reviewed same-adapter plugin texture path, record surface-acquisition/callback delay as well as backend timing, and establish plugin B580 texture functionality, recording continuity and correctness at comparable effective settings; diagnose input integration/backend/device/resource/parameter differences first; (3) then compare the same-adapter implementation with B580-render/UHD-encode, accounting for transfer and encoder hardware changes. Existing raw-only E/F demonstrates a high-load cost in that input path, but does not set the project architecture mainline. Preserve raw as compatibility and experiment where justified. Cross-adapter feasibility may proceed in parallel if it informs the separation, without locking transport.

**Decision/authorization:** keep Draft PR #2 open and preserve P1/P1.1 evidence. This Change records bounded architecture reassessment and feasibility only. The next production route must enter a suitably scoped reviewed Change after the maintainer assesses evidence. Do not merge/archive, change formal behavior contracts, or lock a major architecture in this research step. HAGS stays enabled, daily OBS/system settings remain untouched, and new game/3DMark or long whole-machine tests need prior agreement. Do not repeat passed tests or build every candidate. See [report 08](../../../../docs/research/same-adapter/08-same-adapter-texture-architecture.md) and [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3).

> Below: original P1.1 engineering decisions and verification approach, retained for the completed work. They describe the completed engineering improvements, not the next encoder input architecture.
## Context

P1 functional behavior is accepted and archived. The P1 source baseline is `14202ec1b6c473fa84cfc244cf6570c33e1eacb3`; the optimized Release build and prior hardware/Portable OBS evidence are recorded in [the P1.1 research report](../../../../docs/research/raw/06-p1.1-architecture-assessment.md). P1.1 engineering improvements are complete. The current direction is evidence-based architecture reassessment and bounded same-adapter texture feasibility, as recorded in [report 08](../../../../docs/research/same-adapter/08-same-adapter-texture-architecture.md).

## Decisions

- Keep P1 formal specs as the functional contract. Prefer changes that preserve that contract and can be verified through source-level invariants, unit tests, reproducible builds, fault injection, or isolated integration tests.
- Make local changes when their maintenance or correctness value is clear and their risk is proportional to the verification available. Do not require full game/system benchmarks for behavior-preserving cleanup or test/build infrastructure work.
- Do not extract a general codec framework before a second codec or pixel format establishes real shared contracts. Keep codec-specific negotiation, metadata, and bitstream handling explicit.
- Keep the single module-level filtered VPL loader, LUID-based device binding, per-instance D3D11/session ownership, internal VPL surfaces, and distinct Encode/Drain/Destroy semantics. Existing P1 hardware and lifecycle evidence support these boundaries.
- Treat the CBR soak and previous resource lifecycle experiments as sufficient for the bounded current conclusion: no persistent growth requiring a development block was observed. Repeat resource experiments only for new anomalous evidence or a modification that exercises the affected lifecycle.
- The real-libobs host now reports startup failures and stops on initial video reset failure. The final isolated host run completed. The cause of the earlier pre-plugin failure remains undetermined.
- Defer high-impact behavior, state-machine, transfer-path, or other major architecture changes when benefit and regression risk require real workload evidence or a project-level tradeoff. Prepare a bounded proposal and validation method before implementing those changes.
- Whole-machine game/3DMark measurements are optional and user-coordinated. HAGS remains enabled; experiments and Portable OBS stay under `_sandbox/`.

## Verification approach

Use the optimized `windows-release` preset as the repeatable software baseline. Register tests that are deterministic and safe for CTest, including Python verifier unit tests under optimized interpreter mode. Keep hardware matrix, media validation, and Portable OBS E2E as explicit environment-dependent steps. For each source change, run the narrow tests that exercise its contract, then Release build, CTest, strict OpenSpec validation, and diff checks as appropriate. Do not interpret test success as proof beyond the assertions and conditions actually covered.

## Implementation handoff

The maintainer approved the internal-surface same-adapter copy route after the probe review. Integration, negative cases and Portable OBS verification belong to the successor Change `same-adapter-texture-input`. The last research-only code baseline is `e2311b6`.
