# AGENTS.md

Concise, durable engineering rules for agents working in `obs-qsv-multiadapter`. Formal functional contracts, detailed state machines, and verification matrices live in `openspec/`; empirical evidence lives in `docs/research/`.

## 0. Product intent and decision discipline (maintainer direction, 2026-12-11)

- The project exists to remove the Intel dGPU + Intel iGPU encoder-selection limitation, providing normal heterogeneous GPU encoding choices with the behavior, efficiency and reliability expected of a hardware encoder. Explicit device selection is independent of the input/transfer mechanism. Reducing recording impact is a goal; neither a historical fault nor a guaranteed performance win is the project's raison d'être.
- Preserve normal same-adapter GPU texture delivery as a foundational capability. Do not force a CPU-readable raw-frame round trip when the render and encoding adapters are the same and texture input is supported. Cross-adapter delivery is a separate engineering problem; select a suitable efficient path based on actual capability and evidence. Raw frames are a compatibility/experimental path where appropriate, not the obligatory common architecture. Do not silently change the selected GPU.
- Establish a credible same-adapter texture baseline against the working official QSV encoder before attributing regressions to cross-adapter transfer. Compare real workloads, render/encode continuity, quality/size, resources and lifecycle at comparable effective settings. Official texture vs plugin texture tests backend plus texture integration; switching target adapter also changes hardware and transfer. Use targeted controls to isolate the differences that matter; do not claim strict single-variable causality from these comparisons.
- **Current baseline fact:** the maintainer's previous Arc B-series encoder-overload problem is resolved in their current environment with HAGS enabled and official B580 QSV. The mechanism is unknown; accept the present working state without demanding historical reproduction. This is NOT a project goal, a reason for the project to exist, a research workstream, or a precondition. Investigate differences introduced by our design/implementation first; only if ordinary explanations and targeted diagnostics are insufficient should obscure driver/Windows/HAGS/OBS interactions or the historical fault become deeper troubleshooting leads. Do not infer a common root cause.
- Correctness, end-to-end efficiency, simplicity, maintainability and scientifically sound comparisons govern architecture selection. Neither modern API usage nor prior investment makes an implementation immutable. Evaluate the smallest sound route (including upstream-derived approaches) and reuse validated mechanisms when appropriate; no speculative framework, gratuitous copies, or blanket rewrite. Review product fit and data flow, not merely conformance to the current plan. Functional/engineering verification does not establish actual-use or architectural acceptance.
- Preserve the P1 raw evidence and use the frozen B580 texture build from `75df7f7` as the same-adapter control for B580 to UHD 770 delivery research. [Report 08, sections 11 and 12](docs/research/same-adapter/08-same-adapter-texture-architecture.md) records stage acceptance and limitations. Major architecture and production decisions require maintainer agreement. Short isolated probes are autonomous. Game, 3DMark and long whole-machine tests require prior agreement.

- Preserve the [accepted single-slot Staging baseline](docs/research/cross-adapter/production-candidate.md) at `34ed8af` for cross-adapter comparisons. Keep its workload binary and the accepted same-adapter control identifiable. Other transport research can proceed independently. Compare effective quality and bitrate on common inputs when changing GPU. [Staging review](docs/research/cross-adapter/10-staging-baseline-review.md) · [Rate control](docs/guides/rate-control.md)

## 1. Scope & Non-Negotiable Constraints

- **Target platform**: Windows x64, OBS Studio 33+ (development & verification baseline: OBS `33.0.3`), standalone plugin (`GPL-2.0-or-later`). Do not add legacy OBS (<33) or non-Windows compatibility layers unless explicitly decided.
- **HAGS**: Hardware-Accelerated GPU Scheduling must stay enabled on the host. Never propose disabling HAGS as a workaround.
- **Isolation**: Never modify the user's daily OBS installation (`C:\Program Files\obs-studio`), user configs (`%APPDATA%\obs-studio`), global plugins (`%ProgramData%\obs-studio\plugins`), or GPU drivers. Use `_sandbox/` inside this workspace for Portable OBS testing and build dependencies.
- **Coexistence**: Keep unique module ID, encoder IDs, locale keys, and log prefix so official `obs-qsv11` remains untouched and usable alongside this plugin.
- **HEVC entry decision (2026-12-12)**: Register only `obs_qsv_ma_hevc_texture`, with explicit GPU selection and delivery based on source/target identity. Retain useful backend plane input and historical evidence. Update useful sandbox fixtures directly and remove obsolete ones. [ADR 0004](docs/adr/0004-hevc-entry.md) records the accepted decision.

## 2. Durable Architecture Invariants

Preserve the hardware-proven P1 behavior and lifecycle as a baseline, not a prohibition on a better architecture. Evaluate alternative mechanisms against the actual contracts and risks; intentional changes require the appropriate OpenSpec update (see active design and specs):

- **VPL Loader & Device Lifecycle**:
  - Maintain a **single module-level `mfxLoader`** configured once with fixed general filters (`IMPL_TYPE_HARDWARE`, `VendorID=0x8086`, `AccelerationMode=VIA_D3D11`). Never mutate config filters after initialization (VPL config filters are cumulative). Synchronize enumeration and `MFXCreateSession(loader, implIdx, ...)` with a mutex and unload only in `obs_module_unload()`.
  - Own **`ID3D11Device` + `ID3D11DeviceContext` + `mfxSession` per encoder instance** with RAII teardown (`MFXVideoENCODE_Close` -> `MFXClose` -> release D3D11 context & device), keeping OBS `destroy()` resource cleanup distinct from standalone EOS drain and fatal-error fast teardown.
- **Surface Allocation**: P1 uses `MFX_IOPATTERN_IN_VIDEO_MEMORY`, `MFXMemory_GetSurfaceForEncode` and WRITE Map/Unmap/Release for raw input. Retain this as verified evidence, not a required operation for GPU texture input. Compare native-resource access, import/sharing and external allocation as appropriate; choose based on actual runtime/resource/synchronization contracts and measured or source-supported benefit. Avoid gratuitous CPU readback/upload.
- **Device Identity**: Match VPL implementations to DXGI adapters strictly via `mfxExtendedDeviceId.DeviceLUID` and verify binding both on D3D11 and VPL (`SetHandle`/`QueryPlatform`). Never silently switch to a different GPU model when the saved device is unavailable or lacks codec support; fail clearly via `obs_encoder_set_last_error()`.
- **Parameters & Runtime Boundaries**:
  - Align generic encoder defaults with official OBS `obs-qsv11`, verify negotiated settings via `Query -> Init -> GetVideoParam`, and do not hardcode machine-specific assumptions as universal rules.
  - `OBS_ENCODER_CAP_PASS_TEXTURE` is validated for the HEVC texture entry within its documented support matrix. Enabling runtime `OBS_ENCODER_CAP_DYN_BITRATE` (`MFXVideoENCODE_Reset`) requires dedicated validation.

## 3. Git, GitHub & Review Workflow

- **Branching**: Lightweight GitHub Flow. Keep `main` clean and traceable; do substantive design/code changes on short-lived branches (`docs/...`, `feat/...`, `fix/...`) and open PRs (Draft PRs for design review).
- **Commits**: Use Conventional Commits (`chore:`, `docs:`, `feat:`, `fix:`, `refactor:`, `test:`) with logical, reviewable granularity.
- **Autonomy vs Confirmation**:
  - Autonomous: local commits on working branches, pushing working branches, opening/updating Draft PRs, running isolated builds/probes in `_sandbox/` and `experiments/`.
  - Require explicit user confirmation: merging into `main`, force-pushing or rewriting published history, changing repo visibility or deleting repos, modifying files outside this workspace, or locking major architectural changes.

## 4. Documentation & Security Hygiene

- Use established terms in UI and documentation. Keep familiar abbreviations such as GPU and ICQ, spell out less familiar ones, and use “码率控制” in Chinese. Keep tooltips focused on choices or exceptions that affect the user.
- Use the root README for capabilities by release/branch and [docs](docs/README.md) for navigation. Update the architecture or guide when behavior or operating instructions change. OpenSpec owns current contracts, proposed deltas and implementation/verification tasks. PRs carry review and acceptance; Issues hold open questions; commits identify exact artifacts and changes.
- Record consequential choices in a short ADR with status, evidence, alternatives actually considered, consequences and conditions for revisiting. A proposed ADR requires a maintainer decision before marking it accepted. Preserve an older decision and link its successor when it changes.
- Put experiments under a research topic. Keep conditions, artifact identity, negative results, reproduction, uncertainties and later corrections together. Preserve original evidence when extracting a guide or ADR; check relative paths and compare the full records on a move. No new global report number is required.
- Always distinguish **verified facts**, **experimental measurements**, **inferences**, and **unverified hypotheses**.
- Use **repo-relative links** or **pinned upstream commit URLs** in all committed documents—never commit `file:///` links, personal absolute user paths, tokens, stream keys, unredacted logs, or large binaries (`_refs/`, `_sandbox/`, `build/`, media files).

## 5. Long-term engineering quality

- Prefer the smallest implementation that satisfies the verified contract. Keep correctness, resource ownership, performance, and maintainability explicit when making changes.
- Treat measurements as evidence for a bounded decision. Separate observed cost from unverified performance hypotheses, and do not add compensating logic without a reproducible failure.
- Before extending the encoder to another codec or pixel format, identify which lifecycle, device-binding, queue, and verification mechanisms are genuinely shared and which require codec-specific contracts. Avoid broad refactors while the current behavior is still being validated.
