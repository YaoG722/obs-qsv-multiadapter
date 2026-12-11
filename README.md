# obs-qsv-multiadapter

Standalone **OBS Studio 33+** hardware video encoder plugin for **Windows x64** that enables explicit, reliable Intel Quick Sync Video (QSV) GPU selection in multi-adapter Intel systems (e.g., Intel Arc dGPU rendering games & OBS + Intel UHD iGPU handling video encoding) using the modern **Intel VPL 2.x** API.

> **Project status (2026-12-11)** — P1 HEVC SDR raw-frame implementation is functionally verified and archived; it is not the accepted product architecture. P1.1 engineering evidence is preserved in [Draft PR #2](https://github.com/YaoG722/obs-qsv-multiadapter/pull/2). High-load Time Spy failed actual-use acceptance for both plugin configurations. Maintainer direction: establish normal same-adapter texture delivery and a credible official-QSV comparison first, then address efficient cross-adapter delivery. Major design selection is under review; no production change has yet been approved. See [AGENTS.md](AGENTS.md), [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3), and [report 07](docs/research/07-timespy-replay-pilot.md).

## Design Goals

- **Normal hardware-encoder behavior**: Separate encoder GPU choice from data delivery; prefer GPU texture input for supported same-adapter use, research efficient cross-adapter delivery, and retain raw input only where appropriate. Compare against the working official QSV baseline, not merely isolated encoding throughput.

- **Independent & Coexisting**: Installed as a standalone OBS 33+ plugin (`obs-qsv-multiadapter`, encoder ID `obs_qsv_ma_hevc`); coexists cleanly alongside official `obs-qsv11` (including same-process dual concurrent encoding) without modifying `libobs` or maintaining an OBS fork.
- **Reliable Multi-Adapter Selection**: Enumerates real Intel VPL 2.x hardware implementations via `mfxExtendedDeviceId.DeviceLUID`, cross-joined to DXGI adapters and deduplicated by physical LUID (filtering virtual display duplicates and software adapters). Persists hardware identity via `Vendor:Device:SubSys + PCI BDF` with strict three-tier deterministic resolution, and **never** silently falls back to another GPU model.
- **Verified P1 backend (not a final architecture constraint)**: Uses `MFX_IOPATTERN_IN_VIDEO_MEMORY` with VPL internal surface allocation (`MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map/Unmap/Release`). The verified P1 path explicitly maps and copies NV12 into the selected encoder's VPL surface. Per-build local measurements and their workload limits are recorded in the research reports, without implying a measured game-wide performance gain.
- **Resource lifecycle** — A module-lifetime loader and per-instance D3D11 device/session support repeated starts. Local 25-cycle backend tests showed stable handle counts. Two 52-cycle Portable comparisons found no measurable sustained handle growth above the official x264 replay baseline within their observation windows.
- **Workflow Preservation**: Uses the native OBS capture pipeline. Portable static-source tests verified 4-track audio, `hybrid_mp4` Recording (`mp4_output`), Replay Buffer (`replay_buffer`), and shared-encoder concurrency with HAGS enabled.

## Repository Structure

```text
obs-qsv-multiadapter/
├── CMakeLists.txt          # Standalone Windows x64 plugin + unit/hardware test build
├── src/                    # Plugin entry, VPL runtime/adapter resolution, VPL 2.x HEVC encoder, OBS adapter
├── data/locale/            # en-US and zh-CN OBS localization strings
├── tests/                  # Standalone unit tests and strict dual-GPU hardware verification matrix
├── docs/research/          # Traceable research findings, source audits, and P1 verification report
├── experiments/vpl-probe/  # Reproducible standalone C++/VPL multi-adapter hardware probes
├── openspec/               # Formal specifications, designs, tasks, and engineering decisions
├── AGENTS.md               # Concise durable engineering rules
└── LICENSE                 # GNU General Public License v2.0 (SPDX: GPL-2.0-or-later)
```

## Build & Isolated Test (Windows x64, MSVC + CMake + Ninja)

Prerequisites (placed in gitignored `_refs/` and `_sandbox/`):
- Pinned `intel/libvpl` (`ec718e8ede859f16d29c3cdeba3a3025031bc83d`, API 2.17) at `_refs/libvpl` (or `-DVPL_SOURCE_DIR=...`)
- Pinned `obs-studio` `33.0.3` (`f2aa9ce69caa7239ef26660b5889de4f53d9880e`) headers at `_refs/obs-studio` (or `-DOBS_SOURCE_DIR=...`)
- Matching `obs.lib` import library at `_sandbox/imports` (or `-DOBS_LIB_DIR=...`)

Run these commands from an x64 Visual Studio Developer PowerShell so the MSVC,
Windows SDK, and Ninja toolchain environment is available:

```powershell
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release
```

The preset uses a fresh `_sandbox/build-release/` directory and leaves the
compiler's standard optimized Release flags in effect. Record the compiler,
SDK, dependency revisions, preset, and built DLL SHA-256 with any performance
measurement. Do not reuse a build directory after changing configurations or
manually overriding its cached compiler flags.

Built OBS 33 plugin package is staged under the selected build directory, for example `_sandbox/build-release/package/obs-qsv-multiadapter/` when using the `windows-release` preset (`obs-qsv-multiadapter.dll` + `data/locale/*.ini`). Deploy only into an isolated Portable OBS instance such as `_sandbox/obs-portable/`.

## Research & Verification Evidence

- [01. Local Environment & OBS 33.0.3 Baseline](docs/research/01-environment-and-baseline.md)
- [02. Ecosystem, Upstream OBS & Third-Party Code Audit](docs/research/02-ecosystem-and-code-audit.md)
- [03. Isolated Multi-Adapter VPL Hardware Experiments](docs/research/03-experiments-and-findings.md)
- [04. Architecture Options, Trade-Offs & Roadmap](docs/research/04-architecture-options-and-roadmap.md)
- [05. P1 Implementation & Verification Report](docs/research/05-p1-verification-report.md)
- [06. P1.1 Architecture Assessment & Performance Baseline Plan](docs/research/06-p1.1-architecture-assessment.md)
- [07. Time Spy Replay Pilot & Raw Delivery Diagnostics](docs/research/07-timespy-replay-pilot.md)
- [08. Same-Adapter Texture Architecture Reassessment](docs/research/08-same-adapter-texture-architecture.md)

## License & Third-Party Dependency Compatibility

This project is licensed under **GPL-2.0-or-later** ([LICENSE](LICENSE)).

| Dependency | Linkage / Usage | Upstream License | Compatibility with GPL-2.0-or-later |
|---|---|---|---|
| `OBS::libobs` (OBS Studio 33+) | Dynamic link (`obs.lib` / `obs.dll`) | GPL-2.0-or-later | Compatible (governs plugin distribution license) |
| `intel/libvpl` (VPL 2.x dispatcher) | Static link (`vpl.lib`) | MIT | Compatible |
| Windows SDK (`d3d11`, `dxgi`, `dxguid`, `cfgmgr32`, `advapi32`) | System library link | Windows OS system libraries | Compatible (GPL system library exception) |
| Intel GPU Driver Runtime (`libmfx64-gen.dll`) | Runtime-loaded from Windows DriverStore by `libvpl` | Proprietary driver component | Not redistributed by this project |
