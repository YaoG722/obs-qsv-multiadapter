# AGENTS.md

Concise, durable engineering rules for agents working in `obs-qsv-multiadapter`. Formal functional contracts, detailed state machines, and verification matrices live in `openspec/`; empirical evidence lives in `docs/research/`.

## 1. Scope & Non-Negotiable Constraints

- **Target platform**: Windows x64, OBS Studio 33+ (development & verification baseline: OBS `33.0.3`), standalone plugin (`GPL-2.0-or-later`). Do not add legacy OBS (<33) or non-Windows compatibility layers unless explicitly decided.
- **HAGS**: Hardware-Accelerated GPU Scheduling must stay enabled on the host. Never propose disabling HAGS as a workaround.
- **Isolation**: Never modify the user's daily OBS installation (`C:\Program Files\obs-studio`), user configs (`%APPDATA%\obs-studio`), global plugins (`%ProgramData%\obs-studio\plugins`), or GPU drivers. Use `_sandbox/` inside this workspace for Portable OBS testing and build dependencies.
- **Coexistence**: Keep unique module ID, encoder IDs, locale keys, and log prefix so official `obs-qsv11` remains untouched and usable alongside this plugin.

## 2. Durable Architecture Invariants

Keep these hardware-proven invariants unless new empirical evidence supersedes them (see active OpenSpec `design.md` and `specs/` for exact parameter contracts, error state machines, and timeout budgets):

- **VPL Loader & Device Lifecycle**:
  - Maintain a **single module-level `mfxLoader`** configured once with fixed general filters (`IMPL_TYPE_HARDWARE`, `VendorID=0x8086`, `AccelerationMode=VIA_D3D11`). Never mutate config filters after initialization (VPL config filters are cumulative). Synchronize enumeration and `MFXCreateSession(loader, implIdx, ...)` with a mutex and unload only in `obs_module_unload()`.
  - Own **`ID3D11Device` + `ID3D11DeviceContext` + `mfxSession` per encoder instance** with RAII teardown (`MFXVideoENCODE_Close` -> `MFXClose` -> release D3D11 context & device), keeping OBS `destroy()` resource cleanup distinct from standalone EOS drain and fatal-error fast teardown.
- **Surface Allocation**: Use `MFX_IOPATTERN_IN_VIDEO_MEMORY` + `MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map(MFX_MAP_WRITE)` / `Unmap` / `Release`. Do not reintroduce legacy external `mfxFrameAllocator` boilerplate without benchmark proof.
- **Device Identity**: Match VPL implementations to DXGI adapters strictly via `mfxExtendedDeviceId.DeviceLUID` and verify binding both on D3D11 and VPL (`SetHandle`/`QueryPlatform`). Never silently switch to a different GPU model when the saved device is unavailable or lacks codec support; fail clearly via `obs_encoder_set_last_error()`.
- **Parameters & Runtime Boundaries**:
  - Align generic encoder defaults with official OBS `obs-qsv11`, verify negotiated settings via `Query -> Init -> GetVideoParam`, and do not hardcode machine-specific assumptions as universal rules.
  - Do not enable runtime `OBS_ENCODER_CAP_DYN_BITRATE` (`MFXVideoENCODE_Reset`) or `OBS_ENCODER_CAP_PASS_TEXTURE` without dedicated validation.

## 3. Git, GitHub & Review Workflow

- **Branching**: Lightweight GitHub Flow. Keep `main` clean and traceable; do substantive design/code changes on short-lived branches (`docs/...`, `feat/...`, `fix/...`) and open PRs (Draft PRs for design review).
- **Commits**: Use Conventional Commits (`chore:`, `docs:`, `feat:`, `fix:`, `refactor:`, `test:`) with logical, reviewable granularity.
- **Autonomy vs Confirmation**:
  - Autonomous: local commits on working branches, pushing working branches, opening/updating Draft PRs, running isolated builds/probes in `_sandbox/` and `experiments/`.
  - Require explicit user confirmation: merging into `main`, force-pushing or rewriting published history, changing repo visibility or deleting repos, modifying files outside this workspace, or locking major architectural changes.

## 4. Documentation & Security Hygiene

- Keep `docs/research/` focused on durable evidence and experiments; keep formal specs/designs/tasks in `openspec/`. Avoid duplicating task lists or detailed spec constants across `AGENTS.md`, OpenSpec, GitHub Issues, and extra markdown trackers.
- Always distinguish **verified facts**, **experimental measurements**, **inferences**, and **unverified hypotheses**.
- Use **repo-relative links** or **pinned upstream commit URLs** in all committed documents—never commit `file:///` links, personal absolute user paths, tokens, stream keys, unredacted logs, or large binaries (`_refs/`, `_sandbox/`, `build/`, media files).

## 5. Long-term engineering quality

- Prefer the smallest implementation that satisfies the verified contract. Keep correctness, resource ownership, performance, and maintainability explicit when making changes.
- Treat measurements as evidence for a bounded decision. Separate observed cost from unverified performance hypotheses, and do not add compensating logic without a reproducible failure.
- Before extending the encoder to another codec or pixel format, identify which lifecycle, device-binding, queue, and verification mechanisms are genuinely shared and which require codec-specific contracts. Avoid broad refactors while the current behavior is still being validated.
