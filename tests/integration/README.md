# P1 Integration & Clean-Room Verification Tools

Reproducible local verification harnesses for `obs-qsv-multiadapter` on Windows x64 (OBS Studio `33.0.3`, HAGS enabled). All runtime artifacts, Portable OBS instances, and media outputs stay strictly inside gitignored `_sandbox/`.

## Prerequisites

1. Build targets via root `CMakeLists.txt` into `_sandbox/build/`:
   - `obs-qsv-multiadapter.dll` (+ `data/locale/*.ini`)
   - `qsv_ma_unit_tests.exe`
   - `qsv_ma_hw_tests.exe`
   - `qsv_ma_handle_diff.exe` (read-only per-PID kernel handle type inspector)
   - `qsv_ma_obs_host_test.exe` (real `libobs` 33.0.3 host integration test)
2. Extract official `OBS-Studio-33.0.3-Windows-x64.zip` into:
   - `_sandbox/obs-clean/` (pristine official OBS, `portable_mode.txt`, **no** `obs-qsv-multiadapter.dll` or third-party plugins)
   - `_sandbox/obs-portable/` (copy with `_sandbox/build/package/obs-qsv-multiadapter/` deployed under `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/`)
3. Place portable `ffmpeg.exe` and `ffprobe.exe` in `_sandbox/tools/ffmpeg/`.

## Running Verification Suites

### 1. Standalone Unit Tests (no GPU required)
```powershell
.\_sandbox\build\qsv_ma_unit_tests.exe
```
Exit code `0` = PASS. Covers persistent key parsing, NV12 dimension validation, 3-tier adapter resolution, LUID deduplication without capability fabrication, non-integer/divisor 90 kHz timestamps, buffer growth, per-NAL AUD-safe IDR header injection, no-progress budget, and deterministic async state-machine paths (`BUSY` known oldest/non-oldest/unknown `syncp`, `MORE_DATA`, `IN_EXECUTION`, `NOT_ENOUGH_BUFFER`, null `syncp` / zero-length rejection, timeout & fatal close).

### 2. Dual-GPU Backend Hardware Matrix + NO-DRAIN / Partial-Init Soaks
```powershell
.\_sandbox\build\qsv_ma_hw_tests.exe _sandbox\test-out\hw-matrix
```
Covers physical dual-GPU discovery, 25-cycle real-frame `WITH-DRAIN` and `NO-DRAIN` (OBS destroy path) soaks on both UHD 770 and Arc B580 (including CBR+LA fallback), 20-cycle partial-Init cleanup, all 4 RCs, `LowPower=Auto/On/Off`, `bframes=0/2/3`, `latency=ultra-low/low/normal`, `59.94 fps` + `1600x900`, 3+ GOP `repeat_headers` + standalone 2nd/3rd IDR tails, and fatal fast teardown + restart. Independently software-decode every dumped `.h265` with `ffmpeg -v error -xerror -f hevc -i <file> -f null -`.

### 3. Real `libobs` 33.0.3 Host Coexistence & Contract Suite
Run from `_sandbox/obs-portable/bin/64bit/` (copying `qsv_ma_obs_host_test.exe` temporarily next to `obs.dll` so `libobs` resolves `../../data/libobs`):
- First-run `adapter_id` materialization & unavailable saved key UI preservation + hard fail
- Same-process concurrent `obs_qsv11_hevc` + `obs_qsv_ma_hevc` dual-encode & tail comparison
- Shared-encoder concurrency (2 outputs sharing 1 encoder)
- Real `obs_encoder_set_frame_rate_divisor(enc, 2)` verification
- Real `libobs` VBR & CQP smoke
- 8-bit SDR `BGRA -> NV12` conversion & `P010`/HDR `PQ` rejection

### 4. Portable OBS 33.0.3 End-to-End & Clean-Room 52-Cycle Handle Attribution
```powershell
python tests\integration\run_portable_obs_suite.py --mode e2e
python tests\integration\run_portable_obs_suite.py --mode b1-soak50 --cycles 52
```
- `--mode e2e` verifies Hybrid MP4 Recording (`mp4_output`), 4-track Replay Buffer (`replay_buffer`), shared-encoder concurrency, 15s sustained 1440p60 load (`outputSkippedFrames == 0`), and clean OBS exit (`0`), decoding every `.mp4` with `ffprobe` + `ffmpeg -xerror`.
- `--mode b1-soak50` runs identical 52-cycle Replay Buffer start/stop & periodic save-restart loops on pristine `_sandbox/obs-clean/` (`obs_x264`, zero plugin) vs `_sandbox/obs-portable/` (`obs_qsv_ma_hevc` UHD 770), writing per-cycle CSVs and per-object-type handle diffs (`qsv_ma_handle_diff.exe`, read-only) plus `+5s`/`+15s` idle snapshots, asserting plugin incremental handle growth `<= 0.20/cycle` (measured `~0.00/cycle`).
