# AGENTS.md

Concise, durable engineering rules for agents working in `obs-qsv-multiadapter`. (OpenSpec and global skill playbooks are maintained externally and are not duplicated here.)

## 1. Scope & Non-Negotiable Constraints

- **Target platform**: Windows x64, OBS Studio 33+ (development & verification baseline: OBS `33.0.3`), standalone plugin (`GPL-2.0-or-later`). Do not add legacy OBS (<33) or non-Windows compatibility layers unless explicitly decided.
- **HAGS**: Hardware-Accelerated GPU Scheduling must stay enabled on the host. Never propose disabling HAGS as a workaround.
- **Isolation**: Never modify the user's daily OBS installation (`C:\Program Files\obs-studio`), user configs (`%APPDATA%\obs-studio`), global plugins (`%ProgramData%\obs-studio\plugins`), or GPU drivers. Use `_sandbox/` inside this workspace for Portable OBS testing and build dependencies.
- **Coexistence**: Keep unique module ID, encoder IDs, locale keys, and log prefix so official `obs-qsv11` remains untouched and usable alongside this plugin.

## 2. Verified Architecture Invariants

Keep these hardware-proven invariants unless new empirical evidence supersedes them:

- **VPL Loader & Device Lifecycle**:
  - Maintain a **single module-level `mfxLoader`** configured once with fixed general filters (`IMPL_TYPE_HARDWARE`, `VendorID=0x8086`, `AccelerationMode=VIA_D3D11`). Never mutate config filters after initialization (VPL config filters are cumulative). Serialize `MFXCreateSession(loader, implIdx, ...)` with a mutex and unload only in `obs_module_unload()`.
  - Own **`ID3D11Device` + `ID3D11DeviceContext` + `mfxSession` per encoder instance**, torn down strictly in order: drain -> `MFXVideoENCODE_Close` -> `MFXClose` -> release D3D11 context & device. (Avoids both Intel driver DLL-reload handle leaks and D3D11-reuse private memory growth.)
- **Surface Allocation**: Use `MFX_IOPATTERN_IN_VIDEO_MEMORY` + `MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map(MFX_MAP_WRITE)` / `Unmap` / `Release`. Do not reintroduce legacy external `mfxFrameAllocator` boilerplate without benchmark proof.
- **Device Identity**: Match VPL implementations to DXGI adapters strictly via `mfxExtendedDeviceId.DeviceLUID`. Persist `Vendor:Device:SubSys + PCI BDF`. Allow automatic re-matching only when PCI BDF shifted and a single unambiguous physical device matches the saved hardware identity and supports the codec; otherwise fail clearly with `obs_encoder_set_last_error()`—never silently switch to a different GPU model.
- **Parameters & Error Handling**:
  - Align generic encoder defaults with official OBS `obs-qsv11` (e.g., `CBR`, `TU4`, `keyint_sec=0`, `bframes=3`, `latency=normal`), plus `low_power=auto`.
  - Compute bitstream buffer size using `GetVideoParam` (`BufferSizeInKB * 1000 * max(1, BRCParamMultiplier)`) and dynamically grow on `MFX_ERR_NOT_ENOUGH_BUFFER`.
  - Verify effective settings (`LowPower`, `LookAheadDepth`, etc.) via `Query -> Init -> GetVideoParam` and log any driver override clearly; do not hardcode machine-specific hardware assumptions as universal rules.
  - Handle `MFX_WRN_DEVICE_BUSY` and `SyncOperation` with a progress-aware timeout budget (60s initial policy to protect long-running Replay Buffers from transient spikes while preventing infinite stalls).
  - Do not enable runtime `OBS_ENCODER_CAP_DYN_BITRATE` (`MFXVideoENCODE_Reset`) without dedicated drain + BRC validation.

## 3. Git, GitHub & Review Workflow

- **Branching**: Lightweight GitHub Flow. Keep `main` clean and traceable; do substantive design/code changes on short-lived branches (`docs/...`, `feat/...`, `fix/...`) and open PRs (Draft PRs for design review).
- **Commits**: Use Conventional Commits (`chore:`, `docs:`, `feat:`, `fix:`, `refactor:`, `test:`) with logical, reviewable granularity.
- **Autonomy vs Confirmation**:
  - Autonomous: local commits on working branches, pushing working branches, opening/updating Draft PRs, running isolated builds/probes in `_sandbox/` and `experiments/`.
  - Require explicit user confirmation: merging into `main`, force-pushing or rewriting published history, changing repo visibility or deleting repos, modifying files outside this workspace, or locking major architectural changes.

## 4. Documentation & Security Hygiene

- Keep `docs/research/` focused on durable evidence and experiments; keep formal specs/designs/tasks in `openspec/`. Avoid duplicating task lists across OpenSpec, GitHub Issues, and extra markdown trackers.
- Always distinguish **verified facts**, **experimental measurements**, **inferences**, and **unverified hypotheses**.
- Use **repo-relative links** or **pinned upstream commit URLs** in all committed documents—never commit `file:///` links, personal absolute user paths, tokens, stream keys, unredacted logs, or large binaries (`_refs/`, `_sandbox/`, `build/`, media files).
