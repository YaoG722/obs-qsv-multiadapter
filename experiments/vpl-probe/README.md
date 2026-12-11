# Standalone Multi-Adapter VPL Hardware Probes

Minimal C++17 verification programs used to empirically validate Intel VPL 2.x multi-adapter behavior on Windows x64 (`Intel Arc B580` + `Intel UHD 770`, HAGS enabled). Results are recorded in [docs/research/foundations/03-experiments-and-findings.md](../../docs/research/foundations/03-experiments-and-findings.md).

## Targets

- `vpl_probe`: DXGI + VPL enumeration (`DeviceLUID`, PCI BDF, DriverStore runtime path), HEVC 1440p60 ICQ=28 TU4 matrix (`VplInternalVidMem` vs `SysMem`, `LowPower` Auto/On/Off), 20-cycle open/close soak, simultaneous dual-GPU sessions.
- `vpl_probe_extra`: Cross-adapter `ID3D11Device::OpenSharedResource` test, UHD 770 VDENC TU1/TU4/TU7 sweep, hardware `MFXVideoDECODE` verification, initial leak isolation loops.
- `handle_check`: 60-cycle handle/memory attribution verifying module-lifetime `mfxLoader` + per-instance `ID3D11Device`/`mfxSession` yields `+0` handle growth and flat memory.
- `feature_matrix`: Single fixed-filter shared `mfxLoader` concurrent dual-GPU test + incremental hardware feasibility matrix (`repeat_headers`, P010/Main10, HDR10, LookAhead, ROI, `Reset()`, AVC, AV1).
- `native_surface_probe`: same-adapter VPL internal NV12 surface native-handle identity, D3D11 copy, explicit-vs-implicit submission/wait behavior, HEVC output and decoded repeating-pattern order on B580/UHD 770.

## Build & Run (Windows x64, MSVC + CMake + Ninja)

Clone [`intel/libvpl`](https://github.com/intel/libvpl) (tested at `ec718e8ede859f16d29c3cdeba3a3025031bc83d`, API 2.17) into `_refs/libvpl` (or pass `-DVPL_SOURCE_DIR=<path>`):

```powershell
git clone https://github.com/intel/libvpl.git _refs/libvpl
git -C _refs/libvpl checkout ec718e8ede859f16d29c3cdeba3a3025031bc83d
cmake -S experiments/vpl-probe -B experiments/vpl-probe/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build experiments/vpl-probe/build
```

Run from `experiments/vpl-probe/build/`:

```powershell
.\vpl_probe.exe
.\vpl_probe_extra.exe
.\handle_check.exe
.\feature_matrix.exe
```

### Native D3D11 surface feasibility probe

Run CMake from an x64 Visual Studio Developer PowerShell/Command Prompt. This target is intentionally an isolated probe, not production encoder code. It encodes 48 synthetic 1440p frames to separate output directories for each adapter, then decodes each stream with VPL and checks the repeating image pattern order.

```powershell
cmake -S experiments/vpl-probe -B _sandbox/native-surface-probe-build -G Ninja `
  -DCMAKE_BUILD_TYPE=Release -DVPL_SOURCE_DIR="$PWD/_refs/libvpl"
cmake --build _sandbox/native-surface-probe-build --target native_surface_probe
New-Item -ItemType Directory -Force _sandbox/native-surface-probe-build/results/B580
New-Item -ItemType Directory -Force _sandbox/native-surface-probe-build/results/UHD770
_sandbox/native-surface-probe-build/native_surface_probe.exe B580 _sandbox/native-surface-probe-build/results/B580
_sandbox/native-surface-probe-build/native_surface_probe.exe UHD770 _sandbox/native-surface-probe-build/results/UHD770
```

The probe compares a copy submitted without an explicit `Flush`, a `Flush` without a host wait, and a `Flush` followed by a D3D11 event-query wait. It also measures a copy-only event completion before any encode work is submitted. In the encode loop it limits in-flight tasks to negotiated `AsyncDepth`, drains the oldest task before acquiring more surfaces, and writes bitstreams only after `MFXVideoCORE_SyncOperation`. The event-wait mode's marker runs in the same D3D11 context after prior frame work, so its wait includes earlier device queue work and is not isolated copy cost. The copy-only marker runs before encode submissions. This microprobe validates mechanism and rough delay sources; its 48-frame wall times are not a throughput benchmark. See [research report 08](../../docs/research/same-adapter/08-same-adapter-texture-architecture.md) for the pinned API contract and recorded results.
