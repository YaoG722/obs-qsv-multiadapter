# Proposal

> **2026-12-11 maintainer direction — supersedes earlier forward plans.** P1.1's engineering improvements and diagnostic evidence remain valid, while its raw-only functional contract describes the historical implementation rather than the product target. This Change now records the active architecture reassessment: establish a credible same-adapter texture path against working official QSV, then assess cross-adapter delivery independently. See [Design](design.md), [AGENTS.md](../../../../AGENTS.md), [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3), and [architecture reassessment](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/same-adapter/08-same-adapter-texture-architecture.md). This is research and bounded isolated feasibility only. It does not authorize production behavior changes, a new functional spec, archive/merge, or whole-machine tests. Those require a reviewed implementation Change or maintainer agreement as appropriate.

## Why

P1 proved explicit Intel encoder-device selection and a working HEVC SDR raw-frame implementation. Subsequent high-load tests showed that current end-to-end performance does not meet the intended use, and raw-only behavior does not establish a suitable product architecture. The project must provide normal same-adapter texture encoding as a baseline capability, compare its backend with official QSV, then evaluate cross-adapter delivery without conflating device selection and frame transfer.

## What Changes

- Reassess the end-to-end architecture from product needs, OBS and oneVPL contracts, existing hardware measurements, and maintenance cost. Do not assume the modern VPL backend or an existing experiment is the optimal design.
- Evaluate a bounded same-adapter texture feasibility route that preserves explicit LUID-selected VPL encoding and avoids unnecessary CPU raw-frame readback. Compare its input-surface ownership and synchronization with the official OBS QSV implementation.
- Prepare a credible same-adapter comparison method against official B580 QSV at comparable effective settings. Separate callback integration, GPU surface movement, encoder backend, and negotiated parameter differences where practical.
- Retain existing raw-frame P1 behavior and its evidence as a compatibility and diagnostic baseline. Treat cross-adapter delivery as a separate problem informed by, but not dictated by, the raw-path results.
- Preserve HAGS and use only project-isolated probes and Portable OBS. New whole-machine/game/3DMark tests require a separately agreed plan.
- Keep the outcome at architecture proposal and isolated feasibility until the maintainer reviews the production route. Update formal behavior contracts in an appropriately scoped follow-up Change before implementation changes those contracts.

## Capabilities

### New Capabilities

None. This Change updates the active P1.1 research and decision scope. Existing formal P1 specs remain the historical verified implementation contract until a reviewed follow-up Change deliberately updates them.

### Modified Capabilities

None. The formal P1 specs remain the current behavior contract. Any intentional behavior change requires a separately reviewed spec update.

## Impact

- Inputs include the P1 baseline, current implementation, pinned OBS 33.0.3 and oneVPL 2.17 sources, official QSV, third-party implementation comparisons, and experiments under `docs/research/`.
- In-scope work includes architecture analysis and bounded isolated same-adapter texture feasibility experiments. Production encoder behavior and formal P1 capabilities are out of scope until a reviewed follow-up Change.
- No changes to daily OBS, user configuration, HAGS, system settings, or graphics drivers. No main merge, OpenSpec archive, codec expansion, or major architecture commitment is included.

## Implementation handoff

The maintainer approved the internal-surface same-adapter copy route after the probe review. Integration, negative cases and Portable OBS verification belong to the successor Change `same-adapter-texture-input`. The last research-only code baseline is `e2311b6`.
