# v0.1.0 performance baseline

[简体中文](benchmark-v0.1.0.zh-CN.md) · [Project home](../../README.md)

This comparison evaluates the effect of OBS Replay Buffer on Time Spy performance using the v0.1.0 release build. Rendering is held on the Arc B580 while the encoding device and encoder implementation vary. Seven valid runs were completed, including two runs of each encoding configuration.

## Test configuration

| Item | Configuration |
|---|---|
| CPU | Intel Core i5-14600K |
| Render GPU | Intel Arc B580 |
| Alternative encoding GPU | Intel UHD Graphics 770 |
| OS | Windows 11, hardware-accelerated GPU scheduling (HAGS) enabled |
| Benchmark | 3DMark Time Spy, default settings |
| OBS | 33.0.3 Portable, elevated, hidden in the system tray |
| Scene | Single Game Capture source |
| Output | Replay Buffer, 2560×1440 at 60 fps |
| Video | HEVC Main, 8-bit NV12, Rec. 709, limited range |
| Rate control | ICQ 28 |
| Target Usage | TU4 |
| GOP / B frames | 2 seconds / 2 |
| Plugin Low Power | Auto; negotiated ON |
| Audio | Four AAC tracks |
| Replay Buffer limits | 18,000 seconds / 9,999 MiB |
| Monitoring | HWiNFO, approximately 2-second sampling |

The plugin DLL was built with MSVC 19.44 from [24cd811a](https://github.com/YaoG722/obs-qsv-multiadapter/commit/24cd811a98fc97b3cfb14ecae913d17063b59f4e). Its identity and actual device binding were verified in all four plugin runs. The official QSV runs used texture input. The plugin runs reported HEVC Main, ICQ 28, TU4, a 120-frame GOP and negotiated GopRefDist 3. The requested B-frame count in official QSV was two.

A is the no-OBS control. B uses the built-in QSV encoder on B580, C uses the plugin's same-adapter texture path on B580, and D uses its cross-adapter staging path to UHD 770. All OBS runs use equivalent Replay Buffer settings. The order was A, B1, C1, D1, B2, C2, D2.

## Benchmark results

| Run | Configuration | Total score | Graphics Score | GT1 fps | GT2 fps | CPU Score |
|---|---|---:|---:|---:|---:|---:|
| A | No OBS | 15074 | 14957 | 97.81 | 85.50 | 15779 |
| B1 | Built-in QSV, B580 | 14681 | 14571 | 94.54 | 83.87 | 15340 |
| C1 | Plugin, B580 | 14690 | 14569 | 94.35 | 84.00 | 15419 |
| D1 | Plugin, UHD 770 | 14086 | 13974 | 90.84 | 80.30 | 14760 |
| B2 | Built-in QSV, B580 | 14713 | 14579 | 94.67 | 83.86 | 15526 |
| C2 | Plugin, B580 | 14685 | 14563 | 94.52 | 83.80 | 15419 |
| D2 | Plugin, UHD 770 | 14061 | 13973 | 90.91 | 80.24 | 14585 |

| Group | Mean Graphics Score | Mean GT1 fps | Mean GT2 fps | Mean CPU Score |
|---|---:|---:|---:|---:|
| A | 14957 | 97.810 | 85.500 | 15779 |
| B | 14575 | 94.605 | 83.865 | 15433 |
| C | 14566 | 94.435 | 83.900 | 15419 |
| D | 13973.5 | 90.875 | 80.270 | 14672.5 |

The full-test scores and FPS come from the 3DMark result XML. Relative results use arithmetic group means, retaining both runs for B, C and D. A has one run. The common-window FPS columns instead average benchmark FPS samples at matching offsets in the scored GT windows, including A at those same offsets.

| Comparison | Graphics Score | GT1 fps | GT2 fps | Common-window GT1 fps | Common-window GT2 fps |
|---|---:|---:|---:|---:|---:|
| B / A | −2.55% | −3.28% | −1.91% | −3.50% | −1.96% |
| C / A | −2.61% | −3.45% | −1.87% | −3.76% | −1.97% |
| D / A | −6.58% | −7.09% | −6.12% | −7.52% | −6.44% |
| C / B | −0.06% | −0.18% | +0.04% | −0.27% | −0.01% |
| D / B | −4.13% | −3.94% | −4.29% | −4.17% | −4.56% |
| D / C | −4.07% | −3.77% | −4.33% | −3.91% | −4.55% |

Graphics Score changed by +0.05% (B), −0.04% (C) and −0.01% (D) between the two rounds. In the two same-adapter comparisons, the plugin scored 2 and 16 points below built-in QSV. Both full GT1 results were slightly lower, while GT2 differences had opposite signs. The small measured differences are retained as a baseline for further comparison; two rounds without randomized ordering are insufficient to establish a persistent sub-percent implementation cost.

The cross-adapter gap is much larger than the observed run-to-run differences. It describes the configured end-to-end workload rather than the isolated cost of staging or encoding.

## Capture coverage and output continuity

The scored test boundaries were identified using the 3DMark workload start/completion events and OBS's complete capture hook log. The six OBS runs captured both graphics tests except the initial 0.108 seconds of C2 GT2. B1 was initially suspected to have missed a capture; the full hook log established that it was valid. A separate launcher attempt failed before a benchmark began and is not a scored run.

| Measure | GT1 | GT2 |
|---|---:|---:|
| Scored test duration, approximately | 58.09 s | 73.08 s |
| Common effective capture window | 58.081 s | 72.962 s |
| Coverage, approximately | 100% | 99.84% |
| OBS missed render frames, all six runs | 0 | 0 |
| OBS encoding skips, all six runs | 0 | 0 |

B1 reported one missed render frame and one encoding skip during initialization, outside the scored window. The other five OBS runs reported neither over the full session.

All six saved replays passed complete HEVC and four-track AAC decoding, with HEVC Main at 2560×1440/60 fps, limited Rec. 709, valid timestamps, unique PTS and strictly increasing DTS per stream. The first video packet was a keyframe and audio/video durations were checked.

For picture analysis, the replay start log anchors the media timeline. Two seconds were trimmed from each end of each common capture window to allow for alignment uncertainty. Consecutive decoded 112×64 grayscale images were compared across 12 segments, covering approximately 44,300 frames. No consecutive identical images were detected at that resolution. This measures exact repeated pictures after scaling, not fine-grained motion cadence, near-repeats or per-frame latency.

## Video bitrate

Bitrates are video-only. Matching graphics-test segments avoids the bias introduced by different amounts of time spent waiting in the replay buffer.

| Run | GT1 (Mbps) | GT2 (Mbps) | Whole replay (Mbps) |
|---|---:|---:|---:|
| B1 | 3.430 | 11.650 | 2.70 |
| B2 | 3.404 | 11.686 | 3.96 |
| C1 | 3.452 | 11.660 | 2.62 |
| C2 | 3.432 | 11.655 | 4.19 |
| D1 | 10.101 | 21.092 | 4.27 |
| D2 | 10.107 | 21.152 | 7.97 |
| B mean (matched clips) | 3.417 | 11.668 | — |
| C mean (matched clips) | 3.442 | 11.658 | — |
| D mean (matched clips) | 10.104 | 21.122 | — |

The plugin on B580 differs from built-in QSV by +0.73% in GT1 and −0.09% in GT2. At ICQ 28, UHD 770 produces approximately 2.94 and 1.81 times the bitrate of the plugin on B580 in GT1 and GT2 respectively. These are not quality-matched comparisons. Higher bitrate is not itself a measure of higher or lower encoding efficiency.

The [rate-control study](../guides/rate-control.md) includes identical-input encoding comparisons, quality measurements and replay capacity estimates.

## Hardware observations

The following ranges summarize mean HWiNFO sensor readings from the scored GT1 and GT2 stages. Sampling was approximately every two seconds.

| Metric | Built-in B580 | Plugin B580 | Plugin UHD 770 |
|---|---:|---:|---:|
| B580 core temperature | 63.1–64.4°C | 62.6–64.8°C | 62.8–64.7°C |
| B580 core clock | 2795–2858 MHz | 2788–2900 MHz | 2805–2881 MHz |
| B580 TGP | 134.6–139.5 W | 135.2–140.7 W | 132.1–134.5 W |
| B580 D3D utilization | 89.5–93.9% | 89.6–95.6% | 91.4–95.6% |
| UHD media engine utilization | 0% | 0% | 56.4–62.1% |

No B580 thermal, PL1, PL2 or PL4 limit flags were observed in the sampled scored graphics windows. The repeated scores and similar temperatures weigh against progressive thermal degradation as an explanation for D's lower performance. The media-engine readings agree with the plugin's GPU binding logs. There was no directly attributable B580 video-encode engine counter.

The cross-adapter CPU Score is 4.84% below the plugin on B580. CPU Score measures a separate benchmark stage, and its lower value does not identify the cause of the graphics gap. No attributable PresentMon per-frame trace was collected; benchmark FPS samples do not establish tail frame latency.

## Interpretation and further work

On this system, running OBS with built-in QSV or the plugin's same-adapter texture path reduces Graphics Score by about 2.6% relative to the no-OBS control. This includes capture, composition and replay buffering, not just encoding. The same-adapter comparison places the two encoder implementations close together, with a small measured deficit to investigate rather than assume to be either an inherent cost or random noise.

Using UHD 770 instead of B580 increases the measured end-to-end graphics cost by about 4.1% relative to built-in QSV on B580. At the same time, the encoding GPU, transfer path and actual bitrate change. Isolating source readback, synchronization, target surface upload, encoder work and shared-system-resource contention requires additional controls. Both plugin paths sustained the configured output without render misses or encoding skips in the scored graphics windows.

Earlier [texture-input](texture-input.md) and [cross-adapter](cross-adapter.md) studies describe the development baselines. In particular, the early staging prototype's 4.10% Graphics Score gap and the production candidate's 2.58% common-window GT1 gap are different measurements under different capture coverage. They cannot be subtracted to infer a regression or optimization gain. This v0.1.0 comparison supplies a consistent reference for both paths and for future same-adapter parity and cross-adapter efficiency work.
