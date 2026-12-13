# obs-qsv-multiadapter

Standalone **OBS Studio 33+** hardware video encoder plugin for **Windows x64** that enables explicit, reliable Intel Quick Sync Video (QSV) GPU selection in multi-adapter Intel systems (e.g., Intel Arc dGPU rendering games & OBS + Intel UHD iGPU handling video encoding) using the modern **Intel VPL 2.x** API.

## Project status · 2026-12-13

| Available today | Evidence and scope |
|---|---|
| **Earlier same-adapter baseline** | The earlier implementation offered raw input and a separate texture encoder for the render adapter. The maintainer accepted B580 build `75df7f7` after a paired 14789/14729 official/plugin graphics score and zero render/output skips in the graphics-test windows. [Same-adapter acceptance](docs/research/same-adapter/08-same-adapter-texture-architecture.md) |
| **Research build** | B580 rendering with UHD 770 encoding works through a dedicated source staging texture, one-frame delay and target-native upload. One full paired run scored 14587/13989 (official B580 / cross-adapter UHD), with zero render/output skips in both graphics windows and two decodable four-track replays. Short event-driven restarts succeeded. See the accepted baseline below for subsequent startup and replay validation. [Research and reproduction](docs/research/cross-adapter/09-cross-adapter-delivery.md) |
| **On main · accepted baseline** | The maintainer accepted `34ed8af` on 2026-12-13. It provides one HEVC texture entry that selects the target GPU and uses same-adapter copy or single-slot cross-adapter Staging. Short layout, recording/replay, coexistence and full Smart Replay Mover checks are recorded with the loaded DLL identity. Two 52-cycle runs matched the empty texture control in handle growth. Paired Time Spy GT1 averaged 2.58% lower FPS with no render or encode skips. GT2 had no common capture window. Tray-mode game replay (1.59 GB), Mover restarts and a separate display capture were verified. A slight hitch on save remains unattributed. Neither five hours nor the 9999 MiB limit was tested. [Candidate evidence and limits](docs/research/cross-adapter/production-candidate.md) · [Quality, bitrate and replay capacity](docs/guides/rate-control.md) |

## Using and developing the plugin

Start with the [build and Portable recording guide](docs/guides/build-and-test.md). The plugin coexists with official QSV and registers only `obs_qsv_ma_hevc_texture`. Choose the GPU and encoding parameters in this entry. The old raw ID is no longer registered. Use an active SDR NV12 texture with the selected GPU. The [architecture overview](docs/architecture.md) traces device binding, pixel ownership and packet delivery. For configuration, hardware comparisons, decisions and the original experiments, use the [documentation index](docs/README.md).

## License & Third-Party Dependency Compatibility

This project is licensed under **GPL-2.0-or-later** ([LICENSE](LICENSE)).

| Dependency | Linkage / Usage | Upstream License | Compatibility with GPL-2.0-or-later |
|---|---|---|---|
| `OBS::libobs` (OBS Studio 33+) | Dynamic link (`obs.lib` / `obs.dll`) | GPL-2.0-or-later | Compatible (governs plugin distribution license) |
| `intel/libvpl` (VPL 2.x dispatcher) | Static link (`vpl.lib`) | MIT | Compatible |
| Windows SDK (`d3d11`, `dxgi`, `dxguid`, `cfgmgr32`, `advapi32`) | System library link | Windows OS system libraries | Compatible (GPL system library exception) |
| Intel GPU Driver Runtime (`libmfx64-gen.dll`) | Runtime-loaded from Windows DriverStore by `libvpl` | Proprietary driver component | Not redistributed by this project |
