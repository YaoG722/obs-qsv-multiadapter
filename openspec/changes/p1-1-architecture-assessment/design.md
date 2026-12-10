# Design

## Context

P1 functional behavior is accepted and archived. The P1 source baseline is `14202ec1b6c473fa84cfc244cf6570c33e1eacb3`; the optimized Release build and prior hardware/Portable OBS evidence are recorded in [the P1.1 research report](../../../docs/research/06-p1.1-architecture-assessment.md). The current phase is engineering improvement, not only architecture research or performance-plan design.

## Decisions

- Keep P1 formal specs as the functional contract. Prefer changes that preserve that contract and can be verified through source-level invariants, unit tests, reproducible builds, fault injection, or isolated integration tests.
- Make local changes when their maintenance or correctness value is clear and their risk is proportional to the verification available. Do not require full game/system benchmarks for behavior-preserving cleanup or test/build infrastructure work.
- Do not extract a general codec framework before a second codec or pixel format establishes real shared contracts. Keep codec-specific negotiation, metadata, and bitstream handling explicit.
- Keep the single module-level filtered VPL loader, LUID-based device binding, per-instance D3D11/session ownership, internal VPL surfaces, and distinct Encode/Drain/Destroy semantics. Existing P1 hardware and lifecycle evidence support these boundaries.
- Treat the CBR soak and previous resource lifecycle experiments as sufficient for the bounded current conclusion: no persistent growth requiring a development block was observed. Repeat resource experiments only for new anomalous evidence or a modification that exercises the affected lifecycle.
- Repairing the real-libobs host harness is worthwhile maintenance but is lower priority than independently verifiable engineering improvements. Its existing failure occurs before plugin loading, so it is not evidence of a plugin defect.
- Defer high-impact behavior, state-machine, transfer-path, or other major architecture changes when benefit and regression risk require real workload evidence or a project-level tradeoff. Prepare a bounded proposal and validation method before implementing those changes.
- Whole-machine game/3DMark measurements are optional and user-coordinated. HAGS remains enabled; experiments and Portable OBS stay under `_sandbox/`.

## Verification approach

Use the optimized `windows-release` preset as the repeatable software baseline. Register tests that are deterministic and safe for CTest, including Python verifier unit tests under optimized interpreter mode. Keep hardware matrix, media validation, and Portable OBS E2E as explicit environment-dependent steps. For each source change, run the narrow tests that exercise its contract, then Release build, CTest, strict OpenSpec validation, and diff checks as appropriate. Do not interpret test success as proof beyond the assertions and conditions actually covered.
