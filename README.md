# obs-qsv-multiadapter

Standalone **OBS Studio 33+** hardware video encoder plugin for **Windows x64** that enables explicit, reliable Intel Quick Sync Video (QSV) GPU selection in multi-adapter Intel systems (e.g., Intel Arc dGPU rendering games & OBS + Intel UHD iGPU handling video encoding) using the modern **Intel VPL 2.x** API.

> **Project Status**: Technical research, upstream/ecosystem source audits, and local dual-GPU hardware experiments (`Intel Arc B580` + `Intel UHD 770`, HAGS enabled) are complete. Entering OpenSpec formal design and P1 prototype implementation.

## Design Goals

- **Independent & Coexisting**: Installed as a standalone OBS 33+ plugin with unique module/encoder IDs; coexists cleanly alongside official `obs-qsv11` (which continues serving same-GPU texture encoding) without modifying `libobs` or maintaining an OBS fork.
- **Reliable Multi-Adapter Selection**: Enumerates real Intel VPL hardware implementations via `mfxExtendedDeviceId.DeviceLUID`, cross-joined to DXGI adapters (automatically filtering virtual display duplicates and software adapters). Persists hardware identity via `Vendor:Device:SubSys + PCI BDF` with safe unique-model re-matching on PCI shift, and **never** silently falls back to another GPU model.
- **Modern VPL 2.x Backend**: Uses `MFX_IOPATTERN_IN_VIDEO_MEMORY` with VPL internal surface allocation (`MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map/Unmap/Release`)—eliminating legacy external D3D11 allocators and delivering 1.5×–1.8× higher throughput than system-memory input on local hardware tests.
- **Leak-Free Lifecycle**: Module-lifetime fixed-filter `mfxLoader` + per-encoder-instance `ID3D11Device` and `mfxSession`—empirically verified to yield `+0` OS handle growth and flat memory across repeated replay-buffer restart cycles.
- **Workflow Preservation**: Preserves native OBS Game Capture, multi-track audio, `hybrid_mp4`, Replay Buffer, and Lua scripts (such as Smart Replay Mover) with HAGS enabled.

## Repository Structure

```text
obs-qsv-multiadapter/
├── docs/research/          # Traceable research findings, source audits, and hardware benchmark records
├── experiments/vpl-probe/  # Reproducible standalone C++/VPL multi-adapter hardware probes
├── openspec/               # Formal specifications, designs, engineering decisions, and change archives
├── AGENTS.md               # Concise engineering rules for coding/review agents
└── LICENSE                 # GNU General Public License v2.0 (SPDX: GPL-2.0-or-later)
```

## Research & Evidence Base

- [01. Local Environment & OBS 33.0.3 Baseline](docs/research/01-environment-and-baseline.md)
- [02. Ecosystem, Upstream OBS & Third-Party Code Audit](docs/research/02-ecosystem-and-code-audit.md)
- [03. Isolated Multi-Adapter VPL Hardware Experiments](docs/research/03-experiments-and-findings.md)
- [04. Architecture Options, Trade-Offs & Roadmap](docs/research/04-architecture-options-and-roadmap.md)

## License & Third-Party Dependency Compatibility

This project is licensed under **GPL-2.0-or-later** ([LICENSE](LICENSE)).

| Dependency | Linkage / Usage | Upstream License | Compatibility with GPL-2.0-or-later |
|---|---|---|---|
| `OBS::libobs` (OBS Studio 33+) | Dynamic link (`obs.lib` / `obs.dll`) | GPL-2.0-or-later | Compatible (governs plugin distribution license) |
| `intel/libvpl` (VPL 2.x dispatcher) | Static link (`vpl.lib`) | MIT | Compatible |
| Windows SDK (`d3d11`, `dxgi`, `dxguid`, `cfgmgr32`, `advapi32`) | System library link | Windows OS system libraries | Compatible (GPL system library exception) |
| Intel GPU Driver Runtime (`libmfx64-gen.dll`) | Runtime-loaded from Windows DriverStore by `libvpl` | Proprietary driver component | Not redistributed by this project |
