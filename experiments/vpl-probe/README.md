# Standalone Multi-Adapter VPL Hardware Probes

Minimal C++17 verification programs used to empirically validate Intel VPL 2.x multi-adapter behavior on Windows x64 (`Intel Arc B580` + `Intel UHD 770`, HAGS enabled). Results are recorded in [docs/research/03-experiments-and-findings.md](../../docs/research/03-experiments-and-findings.md).

## Targets

- `vpl_probe`: DXGI + VPL enumeration (`DeviceLUID`, PCI BDF, DriverStore runtime path), HEVC 1440p60 ICQ=28 TU4 matrix (`VplInternalVidMem` vs `SysMem`, `LowPower` Auto/On/Off), 20-cycle open/close soak, simultaneous dual-GPU sessions.
- `vpl_probe_extra`: Cross-adapter `ID3D11Device::OpenSharedResource` test, UHD 770 VDENC TU1/TU4/TU7 sweep, hardware `MFXVideoDECODE` verification, initial leak isolation loops.
- `handle_check`: 60-cycle handle/memory attribution verifying module-lifetime `mfxLoader` + per-instance `ID3D11Device`/`mfxSession` yields `+0` handle growth and flat memory.
- `feature_matrix`: Single fixed-filter shared `mfxLoader` concurrent dual-GPU test + incremental hardware feasibility matrix (`repeat_headers`, P010/Main10, HDR10, LookAhead, ROI, `Reset()`, AVC, AV1).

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
