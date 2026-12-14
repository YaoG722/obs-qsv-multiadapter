# HEVC integration and clean-room verification tools

Reproducible local verification harnesses for `obs-qsv-multiadapter` on Windows x64 (OBS Studio `33.0.3`, HAGS enabled). All runtime artifacts, Portable OBS instances, and media outputs stay strictly inside gitignored `_sandbox/`.

## Prerequisites

1. Build targets via root `CMakeLists.txt` into `_sandbox/build-release/` using the `windows-release` preset. Run configure/build from an x64 Visual Studio Developer shell:
   - `cmake --preset windows-release`
   - `cmake --build --preset windows-release`
   - `obs-qsv-multiadapter.dll` (+ `data/locale/*.ini`)
   - `qsv_ma_unit_tests.exe`
   - `qsv_ma_hw_tests.exe`
   - `qsv_ma_handle_diff.exe` (read-only per-PID kernel handle type inspector)
   - `qsv_ma_obs_host_test.exe` (real `libobs` 33.0.3 host integration & pure `libobs` attribution harness)
2. Extract official `OBS-Studio-33.0.3-Windows-x64.zip` into:
   - `_sandbox/obs-clean/` (pristine official OBS, `portable_mode.txt`, **no** `obs-qsv-multiadapter.dll` or third-party plugins)
   - `_sandbox/obs-portable/` (copy with `_sandbox/build-release/package/obs-qsv-multiadapter/` deployed under `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/`)
3. Place portable `ffmpeg.exe` and `ffprobe.exe` in `_sandbox/tools/ffmpeg/`.

## Running Verification Suites

The plugin registers only `obs_qsv_ma_hevc_texture`. The backend plane-input tests remain useful independently. Historical Raw result sets describe their frozen versions. Long-duration soaks and whole-machine/game benchmarks require maintainer coordination.

The E2E runner records the loaded plugin path and SHA-256 in `loaded-plugin.json`, and retains `obs.log` and local wall-clock start request times in `start-requests.json`. `--adapter-key` explicitly selects the target GPU. An unset key uses the identified render GPU. `--output-width` and `--output-height` set the requested output. Verification expects the actual OBS main-mix alignment (width down to 4, height down to 2).

### 1. Standalone Unit Tests (no GPU required)
```powershell
ctest --preset windows-release
```
Exit code `0` = PASS. Covers persistent key parsing, NV12 dimension validation & non-16-aligned crop-edge padding, 3-tier adapter resolution, LUID deduplication without capability OR-merging, non-integer/divisor 90 kHz timestamps, buffer growth, per-NAL AUD-safe IDR header injection, no-progress budget, and deterministic async/Close state-machine paths (`BUSY` known/unknown `syncp`, `MORE_DATA`, `IN_EXECUTION`, `NOT_ENOUGH_BUFFER`, null `syncp` / zero-length rejection, immediate abort of `Close()` flush after sync fatal, and `MarkFatalFromCallback` fast teardown).

### 2. Dual-GPU Backend Hardware Matrix + Extended B580 Memory Soak
```powershell
.\_sandbox\build-release\qsv_ma_hw_tests.exe _sandbox\test-out\hw-matrix
.\_sandbox\build-release\qsv_ma_hw_tests.exe --b580-mem-soak 80
.\_sandbox\build-release\qsv_ma_hw_tests.exe --b580-cbr-soak 50
```
- Default mode covers physical dual-GPU discovery, 25-cycle real-frame `WITH-DRAIN` and `NO-DRAIN` (OBS destroy path) soaks on both UHD 770 and Arc B580 (including CBR+LA fallback), 20-cycle partial-Init cleanup, all 4 RCs, `LowPower=Auto/On/Off`, `bframes=0/2/3`, `latency=ultra-low/low/normal`, `59.94 fps` + `1600x900`, 3+ GOP `repeat_headers` + standalone 2nd/3rd IDR tails, and simulated fatal fast teardown + restart. Independently software-decode every dumped `.h265` with `ffmpeg -v error -xerror -f hevc -i <file> -f null -`.
- `--b580-mem-soak 80` runs a dedicated standalone 80-cycle Arc B580 ICQ `NO-DRAIN` soak with equal `+5s`/`+15s` idle rest at warmup (`c5`) and end (`c80`) plus intermediate samples every 10 cycles. A successful exit confirms encoding, teardown and sampling completed. The reported resource deltas are observations requiring interpretation.
- `--b580-cbr-soak 50` reproduces the 1280x720 at 60 fps CBR+LookAhead fallback case in a 50-cycle Arc B580 `NO-DRAIN` run. It asserts the negotiated `LookAheadDepth` is zero, samples process handles/private bytes immediately and after equal idle rests at `c5`, `c25`, and `c50`, and reports interval deltas. A successful exit confirms encoding, teardown, the expected fallback and sampling completed. Resource deltas remain observations, not leak thresholds.

### 3. Real `libobs` 33.0.3 Host Coexistence & Pure `libobs` Attribution
Run from `_sandbox/obs-portable/bin/64bit/` (or `_sandbox/obs-clean/bin/64bit/` for pure `libobs`, copying `qsv_ma_obs_host_test.exe` temporarily next to `obs.dll` and deleting the copy afterward):
```powershell
.\qsv_ma_obs_host_test.exe
.\qsv_ma_obs_host_test.exe --pure-libobs-attribution 15
```
- Default mode verifies first-run `adapter_id` materialization & unavailable key preservation, same-process concurrent `obs_qsv11_hevc` + `obs_qsv_ma_hevc_texture`, shared-encoder concurrency, real `obs_encoder_set_frame_rate_divisor(enc, 2)`, VBR/CQP smoke, and rejection of output without active NV12 textures, CPU-only scaling, high-bit-depth formats and HDR. Both official/plugin stop orders are checked.
- `--pure-libobs-attribution 15` loads **only** `obs-x264.dll` and `obs-ffmpeg.dll` (zero `obs-websocket`, zero Qt, zero `obs-qsv-multiadapter`) and executes 15 official `replay_buffer` Start/Stop cycles to reproduce the upstream OBS `33.0.3` `libobs/obs-output.c` `+2 handles/cycle` baseline independently.

### 4. Isolated Portable OBS 33.0.3 End-to-End & Clean-Room Attribution Runner
`tests/integration/run_portable_obs_suite.py` enforces strict sandbox isolation at runtime:
- Rejects any `obs_root` / `out_dir` outside `<repo>/_sandbox/` (and requires `portable_mode.txt` on `obs_root`).
- Refuses to delete any existing non-empty `out_dir` lacking our dedicated `.qsv_ma_test_out_dir` marker.
- Uses a dynamically allocated free localhost port + ephemeral random `obs-websocket` v5 password (`auth_required=true`), verifies the connected instance matches the isolated `P1Auto` profile, and disables `obs-websocket` server on teardown.
- Uses bounded timeouts for all status/file waits and fails explicitly if process/handle sampling fails.

```powershell
python tests\integration\run_portable_obs_suite.py --mode e2e --out-dir _sandbox/test-out/same
python tests\integration\run_portable_obs_suite.py --mode e2e --adapter-key <persistent-key> --out-dir _sandbox/test-out/cross
python tests\integration\run_portable_obs_suite.py --mode b1-soak50 --cycles 52 --adapter-key <persistent-key>
python tests\integration\run_portable_obs_suite.py --mode qsv11-normal --cycles 8
python tests\integration\run_portable_obs_suite.py --mode clean-manual-gui --cycles 7
```
- `--mode e2e`: Hybrid MP4 Recording, 4-track Replay Buffer, shared-encoder concurrency, 15s dynamic-source 60fps smoke (`outputSkippedFrames == 0`), and `ffprobe`/`ffmpeg -xerror` verification.
- `--mode b1-soak50`: Clean-room 52-cycle comparison between pristine `_sandbox/obs-clean/` (`obs_x264`, zero plugin) and `_sandbox/obs-portable/` (the selected `obs_qsv_ma_hevc_texture` GPU) with per-cycle CSVs, per-object-type handle diffs, and equal `+15s` rest. Each group saves the OBS log through exit, both idle endpoints in `resources.json`, and `loaded-plugin.json` (null after checking the clean process). For the cross-adapter comparison, supply the target key and verify the bound GPU and input mode in the log. Each group writes start attempts and errors, observed active/inactive states and stable filenames to `requests.jsonl`. Cross-check these with the actual start, write and stop lines in `obs.log`. The numerical handle gate compares against x264, which does not exercise OBS GPU texture delivery. A failed comparison calls for a matching texture control before attributing the difference to the plugin. Use the recorded private bytes, thread samples and exit diagnostics to judge the remaining resource criteria.
- `--mode qsv11-normal`: Normal-interval check (`2.5s` active + `2.0s` stop rest + `+15s` final rest) on pristine `_sandbox/obs-clean/` using official `obs_qsv11_hevc`.
- `--mode clean-manual-gui`: Launches pristine `_sandbox/obs-clean/` with `obs-websocket` explicitly **disabled** (`server_enabled=false`), zero plugins/scripts, and samples per-object-type handles across manual native GUI Replay Buffer clicks.


### Independent-review regressions

The Python verifier unit tests are registered with CTest when a Python 3 interpreter is available. CTest runs them with `-B -O`, covering a WebSocket HTTP-upgrade/Hello frame received in one read, optimization-safe acceptance gates, and malformed fourth-audio-track fixtures. The E2E runner validates packet timestamps on every expected track, decodes every track, and compares each audio duration to video. To run the verifier test alone, use `ctest --preset windows-release -R portable_verifier_unit_tests`.

To repeat the first-selection GUI check, start a fresh sandbox Portable advanced-output profile with x264 recording and no saved adapter key. In Settings → Output → Recording select the multi-adapter HEVC encoder, leave the GPU preselection untouched and save the output settings. Inspect the profile’s `recordEncoder.json`, restart the same profile, record, and compare the saved PCI key with the binding log. Closing OBS while recording is active shows OBS's native active-output confirmation dialog. Confirm it to exercise normal output finalization and shutdown.

The `b1-soak50` mode verifies every saved replay from both the clean x264 control and plugin groups, including codec identity, all expected AAC tracks, packet timestamps, per-track durations and software decoding.

## Short Staging layout and failure matrix

```powershell
./_sandbox/build-release/qsv_ma_staging_tests.exe _sandbox/test-out/staging
```

This opt-in hardware executable exercises 24 dynamic NV12 frames at 2560×1440, 1920×1080 and exact 1918×1078. It compares independent Y/UV strides and cross-adapter Staging, key/PTS continuity, first-callback no-packet behavior, EOS packet accounting and failure after consuming the old slot. Invalid owner, array, geometry, usage, readiness and mutex key are checked. Software-decode every emitted HEVC stream and compare same-target Raw/Staging decoded NV12. This executable is deliberately outside automatic CTest GPU execution.

## Full Smart Replay Mover fixture

```powershell
python tests/integration/run_smart_replay_mover.py --script _sandbox/tools/mover.lua --adapter-key <persistent-key> --out-dir _sandbox/test-out/mover
```

Save the [upstream v2.21.1 Lua script](https://github.com/SlonickLab/Smart-Replay-Mover/blob/c81aa4465d71eb9bf54b97774ac3abad62c05d09/Smart%20Replay%20Mover.lua) as `_sandbox/tools/mover.lua` before running the command. The fixture loads that full script and the event-only observer, uses sandbox source/destination folders, and performs two saves/moves/restarts. It verifies actual module identity, the script's active-buffer confirmations, event order, absence of retry/safety timeout, four AAC tracks, full decode and strict dynamic frame markers. It retains result JSON, OBS log, resources and moved media. Notifications, sound, thumbnails, application detection and auto-start are disabled. The script's update-check temporary files are redirected inside the fixture directory.

The short fixture uses 18000 seconds / 9999 MiB limits with small files. See [replay events and resource controls](../../docs/research/output-lifecycle.md) and [startup crossover](../../experiments/cross-adapter/README.md#scheduling-controls).

## Local HEVC streaming

Use a fresh Portable profile and a moving synthetic source. Start an SRT receiver with a build of FFmpeg that supports SRT. From the repository root, choose an unused loopback port and a new output filename.

```powershell
_sandbox/tools/ffmpeg/ffmpeg.exe -n -f data -i "srt://127.0.0.1:19052?mode=listener" -map 0 -c copy -f data _sandbox/received.ts
```

In Settings → Stream select Custom and enter `srt://127.0.0.1:19052` with an empty key. In Advanced Output → Streaming choose QuickSync HEVC (GPU Selection), CBR 5000 Kbps, TU4, B3, Normal, Auto and a two-second keyframe interval. Stream a 1440p60 NV12 Rec. 709 scene for about twelve seconds. Stop in OBS and confirm the output becomes inactive. Restart the listener for each GPU.

```powershell
_sandbox/tools/ffmpeg/ffprobe.exe -v error -select_streams v:0 -show_streams -show_packets -of json _sandbox/received.ts
_sandbox/tools/ffmpeg/ffmpeg.exe -v error -xerror -i _sandbox/received.ts -map 0:v -f null -
_sandbox/tools/ffmpeg/ffmpeg.exe -v info -i _sandbox/received.ts -map 0:v -c copy -bsf:v trace_headers -f null - 2>&1 | Select-String 'nal_unit_type'
```

The listener copies the MPEG-TS bytes without remuxing. FFmpeg can report an input I/O error on sender disconnect. Check the saved stream separately. Confirm HEVC Main, increasing DTS, display-order PTS spacing and VPS/SPS/PPS at successive IDRs. At 60 fps expect 1500 ticks per frame on the 90 kHz clock and an IDR every 120 frames. Inspect the final reordered group separately. Compare OBS render and encoding lag with SRT drops and received content. These counters measure different events.

[OBS filters the Advanced list](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/settings/OBSBasicSettings_Stream.cpp#L1653-L1725) using the service or protocol output codecs. The [custom service](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/rtmp-services/rtmp-custom.c#L112-L143) selects SRT by URL and enables repeated headers. The [MPEG-TS output](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-ffmpeg/obs-ffmpeg-mpegts.c) accepts HEVC. Check `Ready on` for binding, delivery and repeat_headers, then compare the negotiated parameters with the [encoder mapping](../../docs/guides/encoder-settings.md).
