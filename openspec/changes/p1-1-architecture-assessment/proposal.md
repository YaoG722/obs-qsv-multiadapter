# Proposal

> **2026-12-11 maintainer direction — supersedes earlier forward plans.** P1.1's completed engineering work and diagnostics remain valid; routine closeout/merge is paused pending architecture reassessment. The existing raw-only P1 contract describes the implementation, not the product target. The next decision is a same-adapter GPU texture architecture and credible comparison against working official QSV, then efficient cross-adapter delivery. See [Design](design.md), [AGENTS.md](../../../AGENTS.md) and [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3). This documentation update authorizes architecture study and bounded isolated feasibility probes, not a production rewrite or a new functional spec. Deliberately changed behavior requires a reviewed follow-up Change; do not archive/merge or run new whole-machine tests without maintainer confirmation.

## Why

P1 established a validated HEVC SDR implementation and a reproducible optimized Windows Release build. Before adding codecs or pixel formats, P1.1 will improve engineering quality where the code and evidence show concrete value, while keeping the accepted P1 behavior contract and avoiding speculative abstraction or costly testing that does not change the decision.

## What Changes

- Reconcile the architecture assessment, build findings, experiments, and current engineering direction in the existing research record.
- Implement bounded, behavior-preserving engineering improvements with value supported by source contracts, existing test coverage, or low-cost targeted verification.
- Improve repeatability of local build and regression verification where changes can be safely tested without hardware or daily OBS.
- Preserve P1 as the immutable functional/performance comparison baseline. Keep HAGS enabled and use only project-isolated build, probe, and Portable OBS environments.
- Defer changes that alter encoder behavior, major ownership/state architecture, codec/pixel-format support, or performance-critical mechanisms with uncertain benefit until evidence and a concrete proposal support them.
- Treat real game/3DMark tests and long-running whole-machine experiments as optional decision tools. They require a separately agreed test plan and are not prerequisites for every engineering improvement.

## Capabilities

### New Capabilities

None. This change is limited to engineering quality and verification infrastructure, preserving the accepted P1 encoder contract.

### Modified Capabilities

None. The formal P1 specs remain the current behavior contract. Any intentional behavior change requires a separately reviewed spec update.

## Impact

- Inputs include the merged P1 baseline `14202ec1b6c473fa84cfc244cf6570c33e1eacb3`, current source, OBS 33.0.3 and oneVPL 2.17 contracts, and evidence under `docs/research/`.
- In-scope work includes source-backed local simplification, build/test reproducibility, and isolated test-tool improvements. Changes must have verification proportional to the affected behavior and risk.
- No changes to daily OBS, user configuration, HAGS, system settings, or graphics drivers. No main merge, OpenSpec archive, product feature expansion, or major architecture commitment is included.
