# Cross-adapter experiments

Use an x64 Visual Studio Developer PowerShell with the [pinned dependencies](../../docs/guides/build-and-test.md) and [Portable fixtures](../../tests/integration/README.md). The [delivery study](../../docs/research/cross-adapter.md) explains which comparisons isolate transfer.

## Surface probes

From the repository root, put FFmpeg under `_sandbox/tools/ffmpeg` and run

```powershell
chcp 65001
cmake -S experiments/cross-adapter -B _sandbox/cross-adapter/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build _sandbox/cross-adapter/build --target staging_probe target_surface
_sandbox/cross-adapter/build/staging_probe.exe _sandbox/cross-adapter/probe.hevc
python experiments/cross-adapter/verify.py _sandbox/tools/ffmpeg/ffmpeg.exe _sandbox/cross-adapter/probe.hevc
_sandbox/cross-adapter/build/target_surface.exe
```

The first probe tests a three-slot bridge and known pixels. The second measures initial UHD surface access without OBS. Both target the Arc B580 and UHD 770 test configuration. For the current single-slot implementation run the [staging delivery tests](../../tests/integration/README.md).

## Identical input comparison

Use a separate export of [the measured backend](https://github.com/YaoG722/obs-qsv-multiadapter/commit/c784435) with [icq-readback.patch](icq-readback.patch) for the additional Query readings. Compile [icq-compare.cpp](icq-compare.cpp) with the exported src/vpl-encoder.cpp and src/vpl-runtime.cpp using MSVC /O2 /MD /EHsc /std:c++17 /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN. Include the exported src and pinned libvpl api directories. Link the Release vpl.lib from the probe build and d3d11, dxgi, dxguid, cfgmgr32, advapi32 and ole32. Name the executable compare.exe.

In an empty working directory inside `_sandbox`, supply any 1440p60 source with at least three seconds of motion as input.mp4. Keep color conversion and frame selection identical by creating the reference once.

```powershell
ffmpeg -v error -i input.mp4 -an -frames:v 180 -pix_fmt nv12 -fps_mode passthrough -f rawvideo reference.nv12
.\compare.exe B580 reference.nv12 arc.hevc
.\compare.exe 770 reference.nv12 uhd.hevc
ffmpeg -v error -xerror -i arc.hevc -pix_fmt nv12 -fps_mode passthrough -f rawvideo arc.nv12
ffmpeg -v error -xerror -i uhd.hevc -pix_fmt nv12 -fps_mode passthrough -f rawvideo uhd.nv12
```

Expect 180 packets and 995,328,000 bytes per raw file. Compare matching frame indices in display order. Compute PSNR from the mean squared difference over all Y, U and V bytes with peak 255. Mixing compressed and raw inputs with different filter time bases skewed the original measurement. The [corrected values](../../docs/guides/rate-control.md) use this direct comparison. A different clip reproduces the method and will yield different values.

## Scheduling controls

The historical trial patches target the same c784435 export. Apply portable.patch and native-update.patch, then order-control.patch. Copy both trial headers into src. Build the Release plugin with BUILD_TESTS=OFF and explicit dependency paths. Deploy it to a separate Portable copy at `_sandbox/stage-portable/obs`. Set STAGE_ADAPTER_ID to the target key from its log. Run [run_paced.py](run_paced.py) with STAGE_CYCLES=1, STAGE_TRACE_EVERY=1, STAGE_IDLE_SECONDS=5 and STAGE_SCHEDULE set to sync, fixed or fifo. Check each run using `python experiments/cross-adapter/check_paced.py RUN_DIRECTORY FFMPEG_EXE` with ffprobe beside FFmpeg. For full-queue tests STAGE_FORCE_NOT_READY injects simulated Map retries. The 2048-row trace cap can limit per-frame comparisons.

For the production startup comparison, apply only [production-preparation-control.patch](production-preparation-control.patch) to a separate [34ed8af](https://github.com/YaoG722/obs-qsv-multiadapter/commit/34ed8af) export. Build once and deploy to the isolated integration fixture. Check the UHD PCI key in [run_production_preparation.py](run_production_preparation.py) against the target machine. Run that script twice with different empty output directories under `_sandbox` passed via --out-dir, once with --order 10 and once with --order 01. A 1 enables preparation for that instance. Compare first-packet logs and decoded markers. A WebSocket response alone measures request acknowledgement.
