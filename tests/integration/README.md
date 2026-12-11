# P1 Integration & Clean-Room Verification Tools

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
- Default mode verifies first-run `adapter_id` materialization & unavailable key preservation, same-process concurrent `obs_qsv11_hevc` + `obs_qsv_ma_hevc`, shared-encoder concurrency, real `obs_encoder_set_frame_rate_divisor(enc, 2)`, VBR/CQP smoke, and `BGRA -> NV12` / `P010` + HDR `PQ` rejection.
- `--pure-libobs-attribution 15` loads **only** `obs-x264.dll` and `obs-ffmpeg.dll` (zero `obs-websocket`, zero Qt, zero `obs-qsv-multiadapter`) and executes 15 official `replay_buffer` Start/Stop cycles to reproduce the upstream OBS `33.0.3` `libobs/obs-output.c` `+2 handles/cycle` baseline independently.

### 4. Isolated Portable OBS 33.0.3 End-to-End & Clean-Room Attribution Runner
`tests/integration/run_portable_obs_suite.py` enforces strict sandbox isolation at runtime:
- Rejects any `obs_root` / `out_dir` outside `<repo>/_sandbox/` (and requires `portable_mode.txt` on `obs_root`).
- Refuses to delete any existing non-empty `out_dir` lacking our dedicated `.qsv_ma_test_out_dir` marker.
- Uses a dynamically allocated free localhost port + ephemeral random `obs-websocket` v5 password (`auth_required=true`), verifies the connected instance matches the isolated `P1Auto` profile, and disables `obs-websocket` server on teardown.
- Uses bounded timeouts for all status/file waits and fails explicitly if process/handle sampling fails.

```powershell
python tests\integration\run_portable_obs_suite.py --mode e2e
python tests\integration\run_portable_obs_suite.py --mode b1-soak50 --cycles 52
python tests\integration\run_portable_obs_suite.py --mode qsv11-normal --cycles 8
python tests\integration\run_portable_obs_suite.py --mode clean-manual-gui --cycles 7
```
- `--mode e2e`: Hybrid MP4 Recording, 4-track Replay Buffer, shared-encoder concurrency, 15s static-source 1440p60 smoke (`outputSkippedFrames == 0`), and `ffprobe`/`ffmpeg -xerror` verification.
- `--mode b1-soak50`: Clean-room 52-cycle comparison between pristine `_sandbox/obs-clean/` (`obs_x264`, zero plugin) and `_sandbox/obs-portable/` (`obs_qsv_ma_hevc` UHD 770) with per-cycle CSVs, per-object-type handle diffs, and primary acceptance checked after equal `+15s` rest.
- `--mode qsv11-normal`: Normal-interval check (`2.5s` active + `2.0s` stop rest + `+15s` final rest) on pristine `_sandbox/obs-clean/` using official `obs_qsv11_hevc`.
- `--mode clean-manual-gui`: Launches pristine `_sandbox/obs-clean/` with `obs-websocket` explicitly **disabled** (`server_enabled=false`), zero plugins/scripts, and samples per-object-type handles across manual native GUI Replay Buffer clicks.


### Independent-review regressions

The Python verifier unit tests are registered with CTest when a Python 3 interpreter is available. CTest runs them with `-B -O`, covering a WebSocket HTTP-upgrade/Hello frame received in one read, optimization-safe acceptance gates, and malformed fourth-audio-track fixtures. The E2E runner validates packet timestamps on every expected track, decodes every track, and compares each audio duration to video. To run the verifier test alone, use `ctest --preset windows-release -R portable_verifier_unit_tests`.

To repeat the first-selection GUI check, start a fresh sandbox Portable advanced-output profile with x264 recording and no saved adapter key. In Settings → Output → Recording select the multi-adapter HEVC encoder, leave the GPU preselection untouched and save the output settings. Inspect the profile’s `recordEncoder.json`, restart the same profile, record, and compare the saved PCI key with the binding log. Closing OBS while recording is active shows OBS's native active-output confirmation dialog. Confirm it to exercise normal output finalization and shutdown.

The `b1-soak50` mode verifies every saved replay from both the clean x264 control and plugin groups, including codec identity, all expected AAC tracks, packet timestamps, per-track durations and software decoding.
