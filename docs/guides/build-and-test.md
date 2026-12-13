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

Use Settings → Output → Advanced → Recording. The plugin provides one multi-adapter HEVC encoder under `obs_qsv_ma_hevc_texture`. Select the intended Intel GPU, NV12, 8-bit SDR and either the output size or GPU rescaling. An initial unset selection uses the identified HEVC-capable render GPU. A saved selection is resolved explicitly. Inspect the selected device and rate-control mode after saving and reopening the profile. Earlier frozen builds retain their historical entries for reproducing the corresponding experiments.

Confirm the loaded module path and DLL SHA-256 against the build under test. In the OBS log check the actual input mode, selected target, render adapter, binding result and negotiated parameters. A process can find an older plugin in another directory. The experimental cross-adapter DLL has its own build procedure and encoder identity. [Cross-adapter reproduction](../research/cross-adapter/09-cross-adapter-delivery.md)

For Hybrid MP4 and four-track native replay, verify a recording and a saved replay separately. Check HEVC decode through the last packet, monotonic DTS per track and audio durations. For a shared encoder, check that the remaining output continues after stopping one. A restart after save is complete when the next buffer is active and can save another file. The candidate has passed two short representative saves, moves and event-driven restarts using the full Smart Replay Mover script. Large files near the configured capacity and prolonged daily use still require their own verification. [Candidate evidence](../research/cross-adapter/production-candidate.md) [Portable commands and checks](../../tests/integration/README.md) · [Frontend replay experiment](../research/cross-adapter/09-cross-adapter-delivery.md#frontend-replay-events-on-the-frozen-cross-adapter-dll)

## Distribution

### Build local review assets

Use Python 3.10+ and Git in an x64 Visual Studio developer PowerShell. Extract the complete [OBS Studio 33.0.3 Windows x64 ZIP](https://github.com/obsproject/obs-studio/releases/tag/33.0.3) including `core` under `_sandbox/obs-clean`. Keep `core` beside `bin` and `data` in any Portable copy. It contains built-in modules such as obs-x264 and the streaming services. The script verifies obs.dll by SHA-256. Run from a clean checkout with the two local Git repositories above, or from a fresh extraction of the companion source ZIP.

```powershell
chcp 65001
python tools/package.py _sandbox/obs-clean/bin/64bit/obs.dll
```

From Git the script exports the exact HEAD and pinned dependency files, generates obs.lib, builds Release, runs CTest and writes the Windows ZIP, companion source ZIP and SHA256SUMS under `_sandbox/packages/<commit-prefix>/`. It refuses to overwrite an existing folder. It stages the complete result in a temporary directory first, so a failed build does not leave a partial candidate at the final path. From the source ZIP the same command builds the DLL under `_sandbox/build-release/package/` using SOURCES.txt. The script checks the manifest pins and obs.dll hash. Verify both ZIPs against the published SHA256SUMS before extraction, then compare the rebuilt DLL with the extracted Windows DLL by SHA-256. Retain the build log locally.

With Python 3.10+, CTest includes the [packaging tests](../../tests/test_packaging.py). Run them separately with `python -B tests/test_packaging.py` to check manifest validation, failed builds and overwrite protection without building a candidate.

The package build uses MSVC 19.52, /experimental:deterministic, a source-root path mapping and /Brepro at link time to control compiler-generated names and PE timestamps. Use the same compiler, SDK and flags for byte comparisons. ZIP timestamps can vary. Run the hardware and Portable checks on the extracted Windows package before publication.

### Manual builds

Use a fresh build directory per candidate. The CMake project version supplies the DLL version and startup log. Set QSV_MA_REVISION to the full clean source commit at configure time. Omit it for local development. Never reuse a cached release revision for a changed tree.

To generate the import library from the matching **official Portable x64** binary, use an x64 developer PowerShell at the source root. The following example expects an extracted OBS 33.0.3 ZIP in _sandbox/obs-clean. Use a new imports directory for this step.

```powershell
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory _sandbox/imports
$names = dumpbin /nologo /exports _sandbox/obs-clean/bin/64bit/obs.dll |
    ForEach-Object { if ($_ -match '^\s+\d+\s+[\dA-F]+\s+[\dA-F]+\s+(\w+)') { $Matches[1] } }
if ($LASTEXITCODE -or $names -notcontains "obs_register_encoder_s") { throw "Check obs.dll" }
@("LIBRARY obs", "EXPORTS") + $names | Set-Content _sandbox/imports/obs.def -Encoding ascii
lib /nologo /machine:x64 /def:_sandbox/imports/obs.def /out:_sandbox/imports/obs.lib
if ($LASTEXITCODE) { throw "Import library generation failed" }
```

For an approved build, record the source and dependency hashes, compiler, SDK, flags and SHA-256 of the loaded DLL. Inspect dumpbin /exports /dependents and the version resource. Expect OBS module entry points, obs.dll, Windows system libraries and the x64 Visual C++ runtime (MSVCP140, VCRUNTIME140, VCRUNTIME140_1 and UCRT on the review build). The dispatcher is static. The Intel driver supplies the hardware runtime separately.

Package one plugin folder with DLL, both locale files, [GPL text](../../LICENSE), the [QSV and libobs notices](../../NOTICE.txt), the [Intel MIT notice](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/LICENSE) and [upstream notices](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/third-party-programs.txt). Exclude OBS binaries, drivers, runtime DLLs, test data and debug files. Verify the extracted package in Portable OBS.

Provide a companion source archive alongside the Windows ZIP with the exact plugin tree including build and installation instructions, the pinned dispatcher source and the complete [libobs directory](https://github.com/obsproject/obs-studio/tree/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs) and OBS COPYING file. The build uses a separate official obs.dll to generate the import library. Keep the [matching OBS source](https://github.com/obsproject/obs-studio/tree/f2aa9ce69caa7239ef26660b5889de4f53d9880e) identifiable when updating this dependency. Include dependency revisions and the import library recipe above. The automatic project archive omits these external trees. Rebuild from the companion archive before publishing. Supply SHA-256 checksums for both archives. Keep published assets immutable and use a new version for fixes.
