# HEVC settings from OBS to the bitstream

This is an implementation and verification guide. [OpenSpec](../../openspec/specs/vpl-hevc-encoding/spec.md) defines required behavior. Follow [OBS properties and creation](../../src/obs-hevc-encoder.cpp) into [VPL setup and packet delivery](../../src/vpl-encoder.cpp). Compare the pinned [official UI](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/obs-qsv11.c), [official encoder](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/QSV_Encoder_Internal.cpp) and [VPL definitions](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h).

## What survives a settings change

[Advanced Output](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/utility/AdvancedOutput.cpp) uses `AdvOut/Encoder` and `streamEncoder.json` for streaming, and `AdvOut/RecEncoder` and `recordEncoder.json` for a separate standard recording encoder. With `RecEncoder=none`, recording and Replay Buffer use the stream encoder. Defaults need not appear in the file. The rate-control callback changes visibility and leaves inactive values alone. Verify Apply, Cancel and reopening in OBS separately from backend tests. Simple Output has a [built-in selection list](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/settings/OBSBasicSettings.cpp#L4908), so use Advanced. A streaming service can filter codecs or impose its own constraints. Runtime bitrate reset is unavailable.

| OBS key and default | Request and interpretation |
|---|---|
| adapter_id, initially unset | Lists physical HEVC-capable Intel adapters and preselects the render GPU when it supports HEVC; otherwise requires an explicit choice. Saved keys resolve by [hardware identity](../../openspec/specs/adapter-selection/spec.md), allowing a unique same-model rematch with a warning, and failing cleanly when a saved GPU is missing or ambiguous. Codec enumeration alone cannot prove support for a particular configuration. |
| profile, main | The OBS entry always supplies HEVC Main (1). The default key remains for existing profiles. Editing it does not enable Main10. The Profile list currently offers only Main. Official QSV can force Main10 for P010. A future 10-bit change should pair input format, profile, surfaces and signal metadata before adding choices. |
| rate_control, CBR | CBR and VBR use bitrate (5000 kbps). VBR also uses max_bitrate (6000 kbps). Each active field accepts 50–200000 in the backend. The UI steps by 50. |
| cqp, 23 | CQP alone sets QPI, QPP and QPB to the same 1–51 base value. Per-block decisions can differ. |
| icq_quality, 23 | ICQ alone sets ICQQuality (1–51, lower favors quality). Compare the same frames across devices. [Quality and file size](rate-control.md) can differ greatly. |
| target_usage, TU4 | TU1 through TU7 request a quality to speed tradeoff. Check the returned TU. Presets can map differently on different GPUs. |
| keyint_sec, 0 | Request 240 frames at zero. For 1–20 seconds round seconds × effective FPS to nearest, bounded to 1–65535. Official code truncates. At 60000/1001 one second gives 60 vs 59. [obs_encoder_video](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c#L1269) supplies the divisor override already. |
| bframes, 3 | 0–3 requests GopRefDist of 1–4. Request pyramid references above one B frame. HEVC IdrInterval=1 requests IDR at each I frame. Inspect actual NAL types and frame order before inferring cadence. |
| repeat_headers, false | Creation-time setting, no UI. The [custom SRT service](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/rtmp-services/rtmp-custom.c#L128-L143) enables it. RepeatPPS and packet-level IDR header handling serve different purposes. Check VPS/SPS/PPS in extra data and independent decoding from later IDRs when enabled. |
| latency, normal | Ultra-low requests AsyncDepth 1 and LookAheadDepth 0. Low and Normal request depth 4 with CBR/VBR lookahead 30 and 60 respectively. Both request 0 for ICQ/CQP. Retaining all three preserves the selection across mode changes. Zero asks for the implementation default. End-to-end delay also depends on reordering, delivery and output. |
| low_power, auto | VPL defines a hint. Auto tries ON first, then may try UNKNOWN. Explicit on/off retain the requested hint through retries. An override under hardware acceleration warns and continues. [UHD measurements](../research/device-binding.md) inform the preference on this host. |

Unknown rate control, TU, latency and power strings currently fall back to CBR, TU4, Normal and Auto respectively. The parser compares ignoring case. Invalid **active** numbers fail validation. A malformed profile can therefore produce a valid but unintended request. Decide how to handle invalid enums before changing compatibility. Avoid silently rewriting saved settings.

## Bitrate arithmetic and negotiation

VBR uses the greater of target and maximum for the requested peak. A lower maximum triggers a warning and leaves the stored value intact. Let T be target, P the resulting peak (T for CBR), M = ceil(P / 65535), D = floor(T / 8). Integer fields hold floor(T/M), floor(P/M) for VBR, floor(2D/M) KB buffer and floor(D/M) KB initial delay. Readback uses the returned multiplier, treating zero as one. Logged kbps and KB already include it. A 5000 kbps CBR request uses 1250/625 KB. Official HasOptimizedBRCSupport gates a 625/312 alternative on API, platform and CBR. Its UI allows up to 10000000 while the [parameter struct](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/QSV_Encoder.h) uses 16-bit rates. Keep the existing model pending evidence on quality and latency.

Query outputs feed Init. Official HEVC lookahead is conditional on LowPower. This backend tries the requested depth, then zero on eligible configuration failures, repeating with driver-default power only for Auto. The observed Init null-pointer status has a narrowly scoped retry. Query and Init reject partial acceleration. Codec, rate method, NV12 and crop are checked, allowing zero crop fields at readback. Profile, frame rate and VUI are observable but lack equivalent hard rejection. Positive Query/Init statuses on a successful attempt are logged. The request and GetVideoParam logs do not expose every intermediate Query change.

Check Main, 8-bit 4:2:0, dimensions, range and color metadata with `ffprobe`. Default/709 maps to 1/1/1, 601 to 6/6/6 and sRGB to 1/13/1 for primaries/transfer/matrix. Full range sets `VideoFullRange`; PQ and HLG are rejected. Match decoded frame count, keyframes, timestamps and color against the input. A file alone cannot prove device binding, power hint, TU or ICQ; check the OBS log for those.

## Reading negotiated values

Measured with the pre-release backend ([e08aec4](https://github.com/YaoG722/obs-qsv-multiadapter/commit/e08aec4)) on Windows x64, B580 `32.0.101.9261` and UHD 770 `32.0.101.7095`. Using [RunEncodeCase](../../tests/hw_matrix_tests.cpp) with 40 generated frames per case on each adapter (1920×1080 at 60000/1001, TU4, B3, one-second GOP, Normal and Auto), both adapters returned GOP 60 and HEVC Main, and all six drained streams decoded cleanly with `ffmpeg -xerror`.

| Input | GetVideoParam on both |
|---|---|
| VBR 70001 / 140000 | 69999 / 139998 kbps, M=3, buffer 17499 KB, initial delay 8748 KB |
| VBR 8000 / 6000 | 8000 / 8000 kbps, M=1 |
| CQP 23 | 23/23/23 |

For both VBR cases, UHD 770 retained lookahead depth 60, whereas B580 `Init` returned `-2` and succeeded after falling back to depth 0. The `libobs` UHD default CBR case returned 5000 kbps and 1250/625 KB. Portable OBS 33.0.3 (`B580 → UHD`, ICQ 28) returned ICQ 28, GOP 120 and reference distance 3, producing a valid Main 2560×1440 60 fps `yuv420p` limited BT.709 recording. These short checks establish parameter mapping and decodability; they do not measure long-term bitrate convergence or rank hardware.

### Low Power on UHD 770

On 2026-12-13, the same Release backend ([e08aec4](https://github.com/YaoG722/obs-qsv-multiadapter/commit/e08aec4)) encoded 120 synthetic NV12 frames per setting on UHD 770 (`32.0.101.7095`). To reproduce, precompute 120 frames at 2560×1440 (`stride=2560`) with [FillSyntheticNv12 and RunEncodeCase](../../tests/hw_matrix_tests.cpp) (60 fps, HEVC Main, ICQ 28, TU4, 2-second GOP, 2 B frames, Normal latency) and time from the first frame submission through the end of `Drain`, running Auto, Off and On in fresh encoder instances.

| Selection | Readback | Frames/s | Packet bytes |
|---|---|---:|---:|
| Auto | On | 126.6 | 6,276,497 |
| Off | Off | 91.8 | 4,322,486 |
| On | On | 121.9 | 6,276,497 |

All three runs returned 120 packets and decoded without errors, with Auto and On producing byte-identical HEVC output. On increased throughput by 33% and packet bytes by 45% versus Off in this sample. A single run per setting cannot establish a speed difference between Auto and On. This test excludes OBS delivery, startup and input generation, and did not measure visual quality, power draw or game performance. The [earlier probe](../research/device-binding.md) used different inputs and timing, and passed `UNKNOWN` directly for Auto, whereas the plugin tries `ON` first.
