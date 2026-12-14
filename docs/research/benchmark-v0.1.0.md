# v0.1.0 performance baseline

[简体中文](benchmark-v0.1.0.zh-CN.md) · [Project home](../../README.md)

This comparison evaluates the effect of OBS Replay Buffer on Time Spy performance using the v0.1.0 release build. Rendering is held on the Arc B580 while the encoding device and encoder implementation vary. Seven valid runs were completed, including two runs of each encoding configuration.

## Test configuration

| Item | Configuration |
|---|---|
| CPU | Intel Core i5-14600K |
| System memory | 32 GiB dual-channel DDR4, Gear 1, approximately 3200 MT/s |
| Render GPU | Intel Arc B580, driver 32.0.101.9261, PCIe 4.0 ×8, Resizable BAR enabled |
| Alternative encoding GPU | Intel UHD Graphics 770, driver 32.0.101.7095 |
| OS | Windows 11 x64 26H2, build 26300.10251, hardware-accelerated GPU scheduling (HAGS) enabled |
| Windows power plan | Balanced, on AC power |
| Benchmark | 3DMark Time Spy, default settings |
| OBS | 33.0.3 Portable, elevated, hidden in the system tray |
| Scene | Single Game Capture source, preview enabled in the saved configuration, no scripts or automatic scene switching |
| Output | Replay Buffer only, 2560×1440 at 60 fps, Hybrid MP4 |
| Video | HEVC Main, 8-bit NV12, Rec. 709, limited range |
| Rate control | ICQ 28 |
| Target Usage | TU4 |
| GOP / B frames | 2 seconds / 2 |
| Latency setting | Normal |
| Plugin Low Power | Auto |
| Audio | Four AAC tracks |
| Replay Buffer limits | 18,000 seconds / 9,999 MiB |
| Monitoring | HWiNFO, approximately 2-second sampling |

The DLL from the v0.1.0 Windows ZIP was built with MSVC 19.44.35230.0. All four plugin runs verified the loaded DLL and device binding. The build, tests and v0.1.0 release are tied to the same source commit. [24cd811a](https://github.com/YaoG722/obs-qsv-multiadapter/commit/24cd811a98fc97b3cfb14ecae913d17063b59f4e)

With Normal latency and ICQ, the plugin requested `AsyncDepth=4` and `LookAheadDepth=0`, the latter selecting the implementation default. Low Power Auto requested ON on the first attempt. All four plugin runs read back those same values, along with HEVC Main, ICQ 28, TU4, `GopPicSize=120`, `GopRefDist=3` and `IdrInterval=1`. The official QSV logs confirm texture input, Normal latency, ICQ 28, TU4, a two-second keyframe interval, two requested B frames and a task pool of four. They did not report negotiated AsyncDepth, LookAheadDepth or Low Power.

A is the no-OBS control. B uses the built-in QSV encoder on B580, C uses the plugin's same-adapter texture path on B580, and D uses its cross-adapter staging path to UHD 770. All OBS runs use equivalent Replay Buffer settings. The order was A, B1, C1, D1, B2, C2, D2.

## Benchmark results

| Run | Configuration | Total score | Graphics Score | GT1 fps | GT2 fps | CPU Score | Common GT1 fps | Common GT2 fps |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| A | No OBS | 15074 | 14957 | 97.81 | 85.50 | 15779 | 98.500 | 86.604 |
| B1 | Built-in QSV, B580 | 14681 | 14571 | 94.54 | 83.87 | 15340 | 94.890 | 84.920 |
| C1 | Plugin, B580 | 14690 | 14569 | 94.35 | 84.00 | 15419 | 94.734 | 85.047 |
| D1 | Plugin, UHD 770 | 14086 | 13974 | 90.84 | 80.30 | 14760 | 91.030 | 81.030 |
| B2 | Built-in QSV, B580 | 14713 | 14579 | 94.67 | 83.86 | 15526 | 95.212 | 84.885 |
| C2 | Plugin, B580 | 14685 | 14563 | 94.52 | 83.80 | 15419 | 94.864 | 84.742 |
| D2 | Plugin, UHD 770 | 14061 | 13973 | 90.91 | 80.24 | 14585 | 91.149 | 81.028 |

| Group | Mean Graphics Score | Mean GT1 fps | Mean GT2 fps | Mean CPU Score |
|---|---:|---:|---:|---:|
| A | 14957 | 97.810 | 85.500 | 15779 |
| B | 14575 | 94.605 | 83.865 | 15433 |
| C | 14566 | 94.435 | 83.900 | 15419 |
| D | 13973.5 | 90.875 | 80.270 | 14672.5 |

The full-test scores and FPS come from the 3DMark result XML. For the common-window columns, the analysis averaged benchmark FPS samples whose timestamps lie in the shared interval for each graphics test, including A at the same offsets. Intervals include the start and exclude the end. A's GT2 workload ended 36 ms before the end of the OBS common window, so its mean uses only the available samples. Across runs and stages, the median interval between FPS samples ranged from 38 to 42 ms. The percentage difference between two groups is `100 × (mean(test) / mean(reference) − 1)`, with equal weight for each run in its group. The calculation uses the displayed three-decimal per-run means for common-window FPS.

The CSV includes the input values for these comparisons, per-run capture and bitrate summaries, and HWiNFO readings averaged over samples from both scored graphics stages. Empty capture and bitrate cells indicate the no-OBS control. The `common_fps_p05` columns use the sample at zero-based index `floor(N / 20)` after sorting the selected FPS samples. [Seven-run data](benchmark-v0.1.0.csv)

| Comparison | Graphics Score | GT1 fps | GT2 fps | Common-window GT1 fps | Common-window GT2 fps |
|---|---:|---:|---:|---:|---:|
| B / A | −2.55% | −3.28% | −1.91% | −3.50% | −1.96% |
| C / A | −2.61% | −3.45% | −1.87% | −3.76% | −1.97% |
| D / A | −6.58% | −7.09% | −6.12% | −7.52% | −6.44% |
| C / B | −0.06% | −0.18% | +0.04% | −0.27% | −0.01% |
| D / B | −4.13% | −3.94% | −4.29% | −4.17% | −4.56% |
| D / C | −4.07% | −3.77% | −4.33% | −3.91% | −4.55% |

Graphics Score changed by +0.05% (B), −0.04% (C) and −0.01% (D) between the two rounds. In the two same-adapter comparisons, the plugin scored 2 and 16 points below built-in QSV. Both full and common-window GT1 results were slightly lower. GT2 differences had opposite signs. Two rounds with fixed ordering leave the repeatability and cause of the same-adapter gap open.

The cross-adapter gap is much larger than the observed run-to-run differences. It describes the configured end-to-end workload rather than the isolated cost of staging or encoding.

## Capture coverage and output continuity

Each scored stage runs from 3DMark's `WORKLOAD_STARTED` to `WORKLOAD_COMPLETED`. Intersecting it with OBS's shared texture capture start and stop events gives each run's coverage. The common window extends from the latest capture start to the earliest end across the six OBS runs, relative to each stage's scored start. Only C2 missed the opening 0.108 seconds of GT2. The full hook log confirmed coverage in B1 after an initial review missed its first hook. A separate launcher attempt failed before a benchmark began.

As a sensitivity check, ending GT2 at A's 73.034 s removes one FPS sample per OBS run. Each run's mean changes by less than 0.011 fps.

| Measure | GT1 | GT2 |
|---|---:|---:|
| Scored test duration, approximately | 58.09 s | 73.08 s |
| Common window relative to scored start | 0.000–58.081 s | 0.108–73.070 s |
| Common effective capture window | 58.081 s | 72.962 s |
| Coverage, approximately | 100% | 99.84% |
| OBS missed render frames, all six runs | 0 | 0 |
| OBS encoding skips, all six runs | 0 | 0 |

B1 reported one missed render frame and one encoding skip during initialization, outside the scored window. The other five OBS runs reported neither over the full session. OBS counters were sampled approximately once a second. Stage deltas use the last sample before the scored start and the last sample at or before completion, with capture coverage checked separately against the hook events.

All six saved replays passed complete HEVC and four-track AAC decoding, with HEVC Main at 2560×1440/60 fps, limited Rec. 709, valid timestamps, unique PTS and strictly increasing DTS per stream. The first video packet was a keyframe and audio/video durations were checked.

For picture analysis, the replay start log anchors the media timeline. Two seconds were trimmed from each end of each common capture window to allow for alignment uncertainty. Consecutive decoded 112×64 grayscale images were compared across 12 segments, covering 44,290 frames. There were zero consecutive exact matches at that resolution. Fine-grained motion cadence and per-frame latency require different measurements.

## Video bitrate

Bitrates are video-only. For each matched clip, the analysis sums video packet bytes whose PTS falls within the trimmed interval and divides by its duration, converting to megabits per second. Matching these segments reduces the effect of different amounts of time spent waiting in the replay buffer.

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

Each range spans the lowest and highest stage means in its group. HWiNFO sampled approximately every two seconds, giving 29–30 readings per GT1 and 36–37 per GT2. The CSV pools the two stages per run and excludes the interval between them.

| Metric | No OBS | Built-in B580 | Plugin B580 | Plugin UHD 770 |
|---|---:|---:|---:|---:|
| B580 core temperature | 61.5–64.6°C | 63.1–64.4°C | 62.6–64.8°C | 62.8–64.7°C |
| B580 core clock | 2754–2886 MHz | 2795–2858 MHz | 2788–2900 MHz | 2805–2881 MHz |
| B580 TGP | 135.1–139.1 W | 134.6–139.5 W | 135.2–140.7 W | 132.1–134.5 W |
| B580 D3D utilization | 90.5–91.0% | 89.5–93.9% | 89.6–95.6% | 91.4–95.6% |
| UHD media engine utilization | 0% | 0% | 0% | 56.4–62.1% |
| Total CPU utilization | 17.3–27.5% | 16.9–28.7% | 17.9–30.2% | 16.9–28.6% |
| CPU package power | 44.2–45.1 W | 47.5–57.3 W | 46.9–50.6 W | 48.3–58.5 W |
| System physical memory in use | 11.39–11.51 GiB | 11.74–12.12 GiB | 11.84–12.15 GiB | 11.96–12.28 GiB |

CPU package power and utilization ranges overlapped across OBS groups. Physical memory readings cover the whole system, with other processes and different amounts of replay already buffered.

No B580 thermal, PL1, PL2 or PL4 limit flags were observed in the sampled scored graphics windows. The repeated scores and similar temperatures weigh against progressive thermal degradation as an explanation for D's lower performance. The media-engine readings agree with the plugin's GPU binding logs. There was no directly attributable B580 video-encode engine counter.

The cross-adapter CPU Score is 4.84% below the plugin on B580. CPU Score measures a separate benchmark stage, and its lower value does not identify the cause of the graphics gap. No attributable PresentMon per-frame trace was collected. Benchmark FPS samples cannot establish tail frame latency.

## Interpretation and further work

On this system, running OBS with built-in QSV or the plugin's same-adapter texture path reduces Graphics Score by about 2.6% relative to the no-OBS control. This includes capture, composition, replay buffering and encoding. The small same-adapter deficit warrants further study to separate implementation costs from run-to-run variation.

Using UHD 770 instead of B580 increases the measured end-to-end graphics cost by about 4.1% relative to built-in QSV on B580. At the same time, the encoding GPU, transfer path and actual bitrate change. Isolating source readback, synchronization, target surface upload, encoder work and shared-system-resource contention requires additional controls. Both plugin paths sustained the configured output without render misses or encoding skips in the scored graphics windows.

Earlier tests used different capture coverage and metrics. The early staging prototype's 4.10% Graphics Score gap and the production candidate's 2.58% common-window GT1 gap therefore cannot be subtracted to estimate a performance change. [Texture-input study](texture-input.md) · [Cross-adapter study](cross-adapter.md)

Future same-adapter work can alternate run order and hold the encoding GPU and effective settings fixed, then profile surface acquisition, synchronization and encoder submission separately to look for costs that can be removed. The goal is to close a repeatable gap and improve on the built-in encoder where the workload permits. Cross-adapter work can use separate controls for transfer and encoder costs. [Ongoing research](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)
