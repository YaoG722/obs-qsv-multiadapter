# Build & isolated test (Windows x64, MSVC + CMake + Ninja)

Prerequisites (placed in gitignored `_refs/` and `_sandbox/`):
- Pinned `intel/libvpl` (`ec718e8ede859f16d29c3cdeba3a3025031bc83d`, API 2.17) at `_refs/libvpl` (or `-DVPL_SOURCE_DIR=...`)
- Pinned `obs-studio` `33.0.3` (`f2aa9ce69caa7239ef26660b5889de4f53d9880e`) headers at `_refs/obs-studio` (or `-DOBS_SOURCE_DIR=...`)
- Matching `obs.lib` import library at `_sandbox/imports` (or `-DOBS_LIB_DIR=...`)

Run these commands from an x64 Visual Studio Developer PowerShell so the MSVC,
Windows SDK, and Ninja toolchain environment is available. Set the console code
page to UTF-8 before configuring so Ninja can track MSVC's localized `/showIncludes`
output correctly:

```powershell
chcp 65001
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

## Check a Portable recording

Use Settings → Output → Advanced → Recording. The PR #6 candidate provides one multi-adapter HEVC encoder under `obs_qsv_ma_hevc_texture`. Select the intended Intel GPU, NV12, 8-bit SDR and either the output size or GPU rescaling. An initial unset selection uses the identified HEVC-capable render GPU. A saved selection is resolved explicitly. Inspect the selected device and rate-control mode after saving and reopening the profile. The frozen main and research builds retain their historical entries for reproducing the corresponding experiments.

Confirm the loaded module path and DLL SHA-256 against the build under test. In the OBS log check the actual input mode, selected target, render adapter, binding result and negotiated parameters. A process can find an older plugin in another directory. The experimental cross-adapter DLL has its own build procedure and encoder identity. [Cross-adapter reproduction](../research/cross-adapter/09-cross-adapter-delivery.md)

For Hybrid MP4 and four-track native replay, verify a recording and a saved replay separately. Check HEVC decode through the last packet, monotonic DTS per track and audio durations. For a shared encoder, check that the remaining output continues after stopping one. A restart after save is complete when the next buffer is active and can save another file. The candidate has passed two short representative saves, moves and event-driven restarts using the full Smart Replay Mover script. Large files near the configured capacity and prolonged daily use still require their own verification. [Candidate evidence](../research/cross-adapter/production-candidate.md) [Portable commands and checks](../../tests/integration/README.md) · [Frontend replay experiment](../research/cross-adapter/09-cross-adapter-delivery.md#frontend-replay-events-on-the-frozen-cross-adapter-dll)
