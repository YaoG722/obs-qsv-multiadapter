# B580 → UHD 770 NV12 delivery

## Decision and evidence

B580 → UHD 770 staging is the candidate for the first usable cross-adapter texture implementation. A single-slot delayed schedule has dynamic decode, real-load and short restart evidence. The research DLL is built from an isolated patched export. The top-level production encoder still provides same-adapter texture and the P1 raw entry. The sections below retain the experiments in order, including earlier scheduling recommendations. [Stage review](10-staging-baseline-review.md) · [Same-adapter control](../same-adapter/08-same-adapter-texture-architecture.md)

### Source and ownership

OBS 33.0.3 creates a default single-sample NV12 texture with render-target and shader-resource bindings and a legacy shared keyed mutex. The Y and UV views refer to the two planes. On the GPU encoder thread OBS supplies the borrowed handle, current key, requested next key and PTS. It propagates the returned key even on callback failure and can reuse the texture for a repeated frame or another encoder. A plugin can open on a separate **source-adapter** D3D11 device, acquire the current key, enqueue a copy into owned storage, then release to the requested key. Keep GPU ordering across release and reuse; advance the returned key only on successful release. Asynchronous work after the handoff must reference the owned copy and saved PTS. Never schedule a later read of the borrowed texture on the assumption that a COM reference preserves its contents. [OBS GPU queue](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c) · [D3D11 texture creation](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs-d3d11/d3d11-texture2d.cpp)

### Short isolated experiment

Release x64, synthetic producer and separate reader D3D11 devices on B580, UHD device selected by VPL runtime and bound by exact LUID. 2560×1440 NV12, 48 frames of four repeating luma/chroma phases. The producer reused one texture with keys 0→1; the reader copied to one of three persistent staging slots under key 1, released to 0 and flushed. Two submissions later it polled READ Map with DO_NOT_WAIT and a bounded deadline. Using the returned RowPitch and plane offset it passed the mapped planes directly to the frozen backend's NV12 fill function. This uses the existing raw **backend input** without registering an OBS raw consumer. The CPU copies into a mapped VPL-managed target, then the backend unmaps, submits and drains. No intermediate packed CPU frame. Three slots and flush per copy are experimental controls.

| Observation, one unpaced run | Result |
|---|---|
| Same handle opened on second B580 / on UHD 770 | S_OK / 0x80070057 |
| Reader acquire + copy submission + release + flush, maximum wall time | 1.473 ms |
| Delayed Map readiness, maximum wall time; still-drawing polls | 0.007 ms; 0 |
| UHD HEVC packets after drain | 48 |
| Independent software decode, frames in expected order | 48; all samples on all three planes matched exactly |
| D3D12 CrossAdapterRowMajorTextureSupported | true on both devices |

The first interval includes mutex acquisition. The second begins after two more submission opportunities; a successful read Map establishes CPU visibility then. Neither is a GPU transfer-duration measurement. Decode after drain establishes eventual encoder consumption. Source generation, CPU filling, one producer texture, an idle machine and serial target submission affect queue depth. This run establishes neither a 60 Hz service bound nor sustained capture under contention. One 1440p frame contains 5,529,600 visible bytes (332 MB/s at 60 Hz per full pass, before padding). Additional staging, driver uploads and target reads can matter even on UMA.

## Candidate disposition

- **Direct legacy handle on UHD.** Failed for the OBS-shaped NV12 resource, with a positive same-adapter open control. Report 03's observation stands; its early raw-only route conclusion is superseded. Sharing an NT handle would require a differently created resource and its own interoperability evidence. [Historical experiment](../foundations/03-experiments-and-findings.md)
- **Independent source-side staging.** Verified including actual target encode and decoded content. Overlap a bounded number of copies with target work. A dedicated worker may reduce callback occupancy but introduces another immediate-context ownership and cancellation boundary. First measure delayed consumption on the existing callback thread. Record full-slot events, outstanding depth, source mutex wait, copy completion, target Map/copy/unmap, packet and PTS delay, and time until OBS can reuse its source. Key release alone does not guarantee the renderer can reacquire immediately under HAGS contention. At 60 Hz a fixed two-frame delay costs about 33 ms; consume oldest ready as soon as practical. Preserve FIFO and account for repeats. Define full-queue and unfinished-tail behavior explicitly before production. OBS destroy cannot deliver arbitrary pending packets. On stop/restart retire old submissions, avoid waiting with an OBS key held, and isolate each instance. Test replay save, shared outputs, stopping the last output and starting again after its stop completes.
- **D3D12 shared cross-adapter heap and fences.** Architecturally plausible. Both feature bits are positive, but neither demonstrates NV12 interoperability. Cross-adapter heaps reside in system memory (L0). Use two D3D12 devices, compatible placed resources and cross-adapter fences in both directions before slot reuse. Microsoft's heterogeneous sample uses a row-major texture where supported and a shared buffer plus footprint copies otherwise. For NV12, verify per-plane footprints, pitches, alignment and states; a buffer can avoid dependence on shared planar texture layout. The cross-adapter resource itself cannot be shared across D3D API versions. Budget for local D3D11↔12 resources and synchronization on **both** adapters, moving the OBS source into a bridge and ultimately delivering to the UHD D3D11 encode surface. The source legacy handle and opaque native VPL surface cannot simply be reinterpreted. Investigate this independently for latency, resource cost, platform coverage and maintenance, including when staging performs well. Require dynamic end-to-end decode before selection. [Microsoft shared heaps](https://learn.microsoft.com/en-us/windows/win32/direct3d12/shared-heaps) · [Microsoft sample](https://github.com/microsoft/DirectX-Graphics-Samples/blob/f07dd946f12850a735847a3eff51e1245a2327aa/Samples/Desktop/D3D12HeterogeneousMultiadapter/src/D3D12HeterogeneousMultiadapter.cpp)
- **VPL ImportFrameSurface / external allocation.** Import describes an external object for a session and requires completion of external synchronization before import. Returned flags distinguish shared and copied imports. No guarantee here grants a UHD session access to B580 allocations. Import may help once a target-local resource exists; weigh an import against one ordinary target-local GPU copy and verify retention through async consumption. An external allocator manages lifetimes without establishing transport. Neither is a first bridge experiment. [Pinned Intel import contract](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxmemory.h)
- **OBS ordinary-frame delivery.** Retain as compatibility and historical workload control. Its render staging/Map and downstream pressure were already measured on this machine. Repeating those tests adds little to the bridge decision. [Report 07](../raw/07-timespy-replay-pilot.md)

## Reproduce

From the repository root in an x64 VS developer shell with pinned libvpl in `_refs/libvpl`, using a fresh sandbox build directory:

```powershell
chcp 65001
cmake -S experiments/cross-adapter -B _sandbox/cross-adapter/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build _sandbox/cross-adapter/build --target staging_probe
_sandbox/cross-adapter/build/staging_probe.exe _sandbox/cross-adapter/probe.hevc
python experiments/cross-adapter/verify.py _sandbox/tools/ffmpeg/ffmpeg.exe _sandbox/cross-adapter/probe.hevc
```

Next review decision: authorize a bounded Portable OBS cross-adapter prototype using delayed staging, exact GPU selection and the existing target backend. Establish callback/packet and stop boundaries in a paced short run before considering a worker or requesting a paired whole-machine test. No production routing, shared-heap design or performance acceptance follows from this probe.

## Portable OBS paced staging trial

Based on merged main c784435 (production 75df7f7). The experimental DLL used for the instrumented run had SHA-256 AEF36A2CD115688F3E477CC70769A1C345E3F0BC6A176A75124590E3D9C2FD1F. OBS 33.0.3 logged HAGS enabled on its render adapter and the experimental encoder ID. Explicit target UHD 770, B580 renderer, 1440p60 limited-range NV12, ICQ28, 2 B-frames, Hybrid MP4 and four AAC tracks. No raw consumer, worker, explicit per-frame Flush, fixed two-tick delay or polling loop. One nonblocking Map per callback against the FIFO head following keyed source copy. Capacity three, explicit failure on exhaustion. At most one submission per callback. This policy cannot catch up once a slot is deferred. Original PTS stays with its slot. Stop destroys the experimental queue.

A dedicated Portable copy rendered a looping ten-bit binary luma marker changing every media frame, 600 distinct frames. Each instance buffered its diagnostic rows until destruction. A first lifecycle run saved replay and recording but restart after the stop log failed to activate within 10 seconds. First target call took 482 ms, OBS reported 21 encoding skips. A second run split backend timings and waited for instance destruction plus one second before restart. Both instances stopped and OBS exited 0. Waiting is a test condition; the underlying frontend timing boundary is unresolved.

| Instrumented run | Shared recording + replay | Restarted replay |
|---|---:|---:|
| OBS callbacks / submitted / emitted packets | 646 / 645 / 639 | 227 / 226 / 220 |
| Maximum occupied slots before Map / tail at destroy | 2 / 1 | 2 / 1 |
| Encoding skips at stop / render skips at pre-stop sample | 23 / 0 | 21 / 0 |
| First target call (ms) | 500.634 | 489.789 |
| Initial surface acquire through pre-Map checks (ms) | 64.938 | 47.148 |
| First target Unmap (ms) | 434.350 | 441.374 |
| Whole callback P99 / max (ms) | 6.670 / 503.175 | 11.948 / 492.618 |

After the first 60 submitted timestamps in each instance, median / P99 times in microseconds:

| Interval | First | Restart |
|---|---:|---:|
| Source acquire | 656 / 943 | 548 / 873 |
| Copy command and keyed release | 75 / 160 | 79 / 155 |
| Oldest source staging Map | 1 / 4 | 1 / 2 |
| Target Map and layout checks | 1676 / 2010 | 1531 / 1932 |
| Target plane fill | 336 / 833 | 353 / 696 |
| Target Unmap | 25 / 47 | 25 / 65 |
| EncodeFrameAsync calls | 46 / 100 | 45 / 145 |
| Backend EncodeFrame plus staging Unmap | 2107 / 2633 | 1955 / 2406 |

These are host intervals. Successful Map establishes CPU visibility. Neither keyed release return nor recurrence of a handle times GPU completion or the renderer's reacquire. Eleven distinct source handles recurred in each instance, including consecutive deliveries during startup backlog. Successful subsequent keyed acquisitions and changing markers establish real reuse. All consumed PTS matched the corresponding callback FIFO prefix. Adjacent repeated input markers numbered 23 and 21; repeated content was preserved at distinct PTS. Counters and timing associate the backlog with startup; no GPU scheduling trace identified the cause inside the driver.

The recording stopped while replay remained active with a single live encoder. Recording and two saved replays passed HEVC/four AAC track decoding, dimensions, packet timestamps and duration checks. Display PTS matched the input luma markers for every decoded frame (421, 604 and 183). Recording had 422 video packets but 421 displayed frames. Restarted replay omitted display tick 181 near its save boundary; adjacent retained frames matched ticks 180 and 182. Its packet/display selection is not proof of a dropped staging slot. Each destroyed instance had one unsubmitted slot and six submitted frames without packets delivered through the callback. The files do not establish lossless tail delivery.

### Reproduction and next comparison

From a fresh sandbox export of c784435, apply the two patches in [the experiment directory](../../../experiments/cross-adapter/) with git apply and copy its two .hpp files into the export's src/. Build the normal plugin target in a separate Release directory, pointing VPL_SOURCE_DIR, OBS_SOURCE_DIR and OBS_LIB_DIR at the workspace dependencies. Copy only this DLL into a separate Portable test copy under _sandbox/stage-portable/obs. From the repo root run python experiments/cross-adapter/run_paced.py then python experiments/cross-adapter/check_paced.py RUN_DIRECTORY FFMPEG_EXE. The FFmpeg directory must include ffprobe.exe. Local log, stats, trace, source clip and media are under _sandbox/stage-portable. The timing patch applies only to the instrumented build.

First compare target preparation costs in isolation: first WRITE Map/fill/Unmap without encode, then repeat on the same session and a fresh session; also compare a UHD-local GPU copy into the native surface. A paced trial with explicit pre-start preparation would test whether moving setup removes startup skips and what it costs to start replay. Adding a worker could isolate short target stalls; absorbing a half-second stall at 60 Hz would require roughly 30 frames, about 158 MiB visible NV12, plus latency. It would not remove the work. Establish a bounded tail and full-queue policy before any production decision. The short synthetic run does not predict GPU contention in a game.

D3D12 shared buffers with per-plane footprints, row-major textures, two local interop endpoints and cross-adapter fences remain independent research options. Compare sync handoffs, latency, allocation count and copy cost even if the staged route meets throughput. Separately compare target-local VPL import/shared versus internal native copy with equivalent source data, returned import flags, retained references and decoded output. The Microsoft heterogeneous sample and pinned Intel contract above provide starting points. No route has product acceptance.

## UHD target delivery and startup controls

### Isolated measurement

[target_surface.cpp](../../../experiments/cross-adapter/target_surface.cpp) uses one runtime loader, two successively created UHD D3D11 devices, six fresh HEVC sessions, two simultaneously retained distinct internal NV12 textures per session, then revisits both. No B580, OBS, packet submission or encoder worker participates. Build target `target_surface` alongside staging_probe and run it without arguments. Times in [raw host measurements, milliseconds](../../../experiments/cross-adapter/target-surface-ms.txt). Each session's first get cost 0.094–0.170 ms. First WRITE Unmap in the four mapped sessions was 0.583, 0.035, 0.039 and 0.039 ms. The largest second-surface Unmap was 0.102 ms. In two native sessions, first UpdateSubresource returned in 1.274 and 1.589 ms; a separate event observation took another 2.334 and 2.076 ms (includes query creation, flush and polling). These settings/host conditions did not reproduce the Portable startup tail. New surface, session and Device alone are insufficient conditions in this experiment.

The prior 48-frame bridge validated consumption but did not time initial target Unmap separately. Report 06's UHD copy trials reported aggregate Unmap means of 11–15 µs. Report 08's UHD native-copy path used already resident sources and timed asynchronous packet processing separately from eight copy-only completion samples. None isolates the first CPU upload inside OBS. VPL defines Unmap as invalidating mapped pointers and unmapping underlying video memory on the last unmap. Its native handle remains borrowed. Official OBS's external allocator can unmap staging and then submit a GPU copy; that illustrates an implementation choice, without identifying the installed Intel internal allocator's operations. [VPL API](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h#L710-L746) · [OBS allocator](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/common_directx11.cpp#L400-L415)

### Identical source staging, alternative target fill

For this exact-sized 1440p trial the mapped source has contiguous NV12 planes at a common pitch. Obtain the unlocked, default-usage, single-subresource NV12 target from the held VPL surface, check owning device, dimensions and zero crop origin, and submit one UpdateSubresource on the encoder's immediate context. Source memory can be unmapped after the call returns. The runtime may perform an internal CPU snapshot and a later GPU copy. No application upload texture, extra thread, pool, copy-completion wait or dummy encode. This does not establish correctness for padded or independently pitched input. [D3D11 upload contract](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-updatesubresource)

Same paced procedure as above, HAGS enabled, one newly launched Portable process per row and two encoder instances per process. Values within each cell are start / restart. P99 excludes the first 60 consumed PTS in each instance.

| Ordered run | First target call ms | First acquire interval ms | First upload call ms | Steady target P99 ms | OBS encoding skips |
|---|---:|---:|---:|---:|---:|
| Previous VPL WRITE | 500.6 / 489.8 | 64.9 / 47.1 | 434.4 / 441.4 (Unmap) | 2.633 / 2.406 | 23 / 21 |
| A native update | 502.9 / 514.3 | 34.6 / 67.6 | 468.1 / 446.7 | 0.896 / 0.891 | 22 / 23 |
| B native + ordinary GPU preparation | 1.256 / 1.691 | 0.167 / 0.169 | 0.897 / 1.362 | 0.941 / 1.198 | 0 / 0 |
| A′ native, preparation removed | 1.653 / 1.673 | 0.168 / 0.186 | 1.331 / 1.253 | 1.336 / 0.828 | 0 / 0 |

B created a separate ordinary NV12 texture after encoder initialization on its creation thread, uploaded gray pixels and waited for a GPU event before returning. Setup/upload/event took 1.172/4.677/4.852 ms first and 0.949/1.422/3.483 ms on restart. There was no VPL surface preparation, fake frame, PTS increment or extra encoding. The first callback used a different thread. A synchronous wait here burdens output creation; frontend thread responsiveness has not been measured. A′ was rebuilt from the saved A source and used a different binary hash. Its fast starts without the control prevent attributing the improvement to B. Short sequential runs cannot isolate driver/device power state, cross-process state, scheduler timing, idle duration or load. No evidence identifies driver initialization or a specific scheduler fault. The long call can occur in a D3D11 upload with no VPL Map/Unmap at all.

All nine files passed HEVC and four AAC track checks and displayed-marker matching at actual PTS. In recording/first replay/second replay order, displayed frame counts and missing display slots were A 419/601/183 and 1/0/1; B 421/602/183 and 0/2/1; A′ 421/603/184 and 0/1/0. For B and A′ the repeating clip also permitted a match in the earlier session for the restarted replay; lifecycle logs identify the instance. All six pre-stop render skip samples were zero. Each instance left one staging slot and six submitted-but-undelivered packets at destruction. The one-submit-per-callback lag remained, and the initially untested full-slot recovery is covered in the later queue section. Use official and frozen same-adapter controls before attributing immediate restart failures, missing saved display slots or backend/output tails to transport.

Reproduce on c784435 with portable.patch plus **native-update.patch in place of timing.patch** and both trial headers. Add ordinary-control.patch on top only for B. Use the preceding paced runner and checker; trace timing columns 10–14 for this variant mean acquisition, native layout/owner checks (plus first-thread log for B), UpdateSubresource, unused, and encode submission. SHA-256 for the deployed builds in A/B/A′ order:

```
AA5ACAAC40D318DF467A77DCE234B2290AD0D570D39A8A3829109B9395DCCCBC
A38FE4509F774111274F2E9F3702627AC8E1E8CC3D228B05D9FD0C8F71E2DAE6
6CE3046FFAE2C7A8D95A901AD5B2FBFF05430219A43E0C39603E0142DA291872
```

Retain direct native update as the next target-side experimental control. Before adding initialization work, compare the **same DLL** with preparation toggled at runtime under recorded equal idle intervals and record first GPU submission/completion and output-start wall time. If a slow launch recurs, capture a short GPU scheduling trace around that launch to separate host delay, queue execution and residency. Keep other transfer/interoperability routes open independently. No whole-machine workload was used.

## Same-binary preparation crossover and paced Y/U/V handoff

Use the native-update and portable patches above, then apply order-control.patch on top of native-update (omit ordinary-control.patch). Copy the current trial headers into the sandbox export and rebuild once. In PowerShell run run_paced.py once with $env:STAGE_ORDER='10' and once with '01', then check each output using check_paced.py. The order selects ordinary UHD texture preparation at encoder creation. The same deployed DLL (SHA256 278DBE3AD78AFE3A9BEEB817BEEB942053E7A15DA12D3675A9653E02D4ED15F2) served all four measured instances. Reproduction uses the same B580 source staging device, UHD VPL device binding, 2560×1440 NV12 SDR at 60 Hz, HAGS enabled and four-track Portable test setup. Each process connected to OBS WebSocket before the first wait; the second wait followed stop and trace emission by the first instance. Waits before request were 5.0000–5.0003 s. OBS continued rendering the marker clip. Physical GPU idle state, residency and first use since system boot were uncontrolled.

| Process / instance | Preparation | Request to first packet ready (ms) | First UpdateSubresource (ms) | Steady target P99 (ms) | OBS encoding skips | Callbacks / staging tail |
|---|---|---:|---:|---:|---:|---:|
| 1 / first | On | 299.0 | 2.774 | 0.981 | 0 | 641 / 1 |
| 1 / rebuilt | Off | 712.6 | 451.791 | 1.550 | 22 | 228 / 2 |
| 2 / first | Off | 677.3 | 450.117 | 0.925 | 22 | 646 / 1 |
| 2 / rebuilt | On | 294.9 | 0.873 | 0.973 | 0 | 211 / 1 |

Cross-process QPC interval starts immediately before the WebSocket request and ends at the backend's first returned packet inside encode_texture2, before OBS dispatch or muxing. In starts.json and trace.txt compute 1000*(last column of a session row minus request)/frequency. Preparation including its event wait took 7.15 / 5.72 ms on the creation thread. These four observations associate preparation with shorter start-to-packet latency in both orders. Earlier fast unprepared launches remain counterexamples to universal necessity. No GPU scheduling trace was collected; CPU intervals cannot identify power, residency or scheduling mechanisms. Stop routine startup sampling here.

The 600-frame looping clip encodes a ten-bit luma ID with independent four-level U and V sequences. Check each displayed frame by media PTS against the consumed FIFO input, require time-varying source chroma and compare a decoded chroma sample to mapped source chroma. The six files passed HEVC/four AAC validation. In process 1 recording/replay/restarted replay there were 421/602/183 displayed frames and 0/2/1 missing display ticks; in process 2, 422/604/182 and 1/0/2. Every displayed ID matched, peak sampled U/V error was zero. One restarted clip also matches an earlier session at another offset because the clip loops. Uniform chroma per frame exercises phase and U/V order; it does not test spatial chroma addressing exhaustively or nonaligned dimensions.

**Queue experiment at the time of commit 2e43f53.** Before the full-queue change, an initial off→on process had 22/0 encoding skips; on its first instance unsuccessful readiness probes at input PTS 0 and 41 left two input frames at stop. The subsequent on→off attempt aborted during the first instance with bounded trial capacity reached, both shared outputs stopped and StopRecord returned 501. The old guard rejected before probing the oldest slot. Its readiness at that particular failure is unknown. Commit 2e43f53 changed the full check to attempt consuming the FIFO head once. The later deterministic test and its bounded-wait follow-up are recorded below. In process 1's rebuilt instance, a second unsuccessful Map at PTS 133 persisted as one extra slot of delay until stop. No production queue policy follows from passing these runs.

OBS calls encode_texture2 once for this encoder and dispatches at most one returned packet, then propagates the key and handles repeated texture slots. The backend similarly returns at most one pending packet per submit. Consuming two ready inputs per callback can move backlog into pending compressed packets; it cannot return two packets through the same ABI. Destroy provides no final packet return channel. Next compare pending staging count, accepted input PTS, delivered packet PTS and saved display PTS across the frozen same-adapter and official QSV controls before choosing catch-up, tail or restart semantics. Retain independent D3D12 sharing/fence, interop, shared-buffer and VPL import candidates. [Pinned OBS GPU encode loop](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c#L145-L205)

## Queue backpressure and replay lifecycle controls

### OBS and backend contracts

OBS 33.0.3 processes one GPU texture callback per encoder per queue entry. It dispatches at most the one packet returned by that callback, then advances `cur_pts` whether the callback returned a packet or not. A failed callback calls `full_stop`, which force-stops every output attached to that encoder. When its available texture queue is empty, the render-side producer increments the repeat count of the queued texture and the GPU encoder thread reuses it at later timestamps. This is OBS's bounded texture reuse behavior, not permission for the encoder plugin to omit an input while reporting success. [Pinned OBS callback and packet dispatch](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c#L145-L205) · [Pinned OBS texture queue and repeat handling](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c#L447-L505) · [Pinned failure handling](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c#L1372-L1402)

The current VPL backend ingests at most one input per call and returns at most one queued packet. VPL asynchronous sync points can retain submitted tasks, and packet production can lag submission. Calling `EncodeFrame` twice to recover a staging backlog would submit two PTS values while OBS can dispatch only one packet in that callback. Since the steady-state backend normally emits one packet per subsequent input, an extra submitted packet can remain as additional compressed-packet latency rather than disappear. A larger catch-up burst can reach the existing bounded packet FIFO. `Drain` has an output vector for isolated backend tests, but OBS `destroy()` has no callback channel for returning drained packets. [Project backend input and packet FIFO](../../../src/vpl-encoder.cpp) · [Project encoder interface](../../../src/vpl-encoder.hpp)

The official QSV texture callback also returns `MFX_ERR_MORE_DATA` as a successful callback with no packet when VPL has not emitted one yet. It still submits the current texture. Its texture copy waits on OBS's keyed mutex with `INFINITE`, copies to the target surface and releases the requested next key. This is a useful reference for callback semantics, not a guarantee that indefinite waits are suitable for this cross-adapter bridge. [Pinned OBS QSV callback](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/obs-qsv11.c#L1240-L1284) · [Pinned QSV shared texture copy](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/common_directx11.cpp#L426-L464)

### Deterministic readiness and full-queue experiment

The trial's `STAGE_FORCE_NOT_READY=N` hook makes the first N staging Map attempts return the same synthetic `DXGI_ERROR_WAS_STILL_DRAWING` status without calling D3D11. It is only an experiment hook. With `STAGE_FORCE_NOT_READY=10`, both Portable OBS encoder instances reached three occupied slots. On the first full entry, the oldest was still not ready. The 991d94b prototype retried that FIFO head at 1 ms intervals with a 16 ms maximum wait. It became readable after a measured host interval of 8.991 ms, after which the current source was accepted and FIFO processing continued. Later schedule comparisons replaced this fixed budget with a configurable test guard. Synthetic statuses do not measure GPU completion or predict a driver delay.

The loaded Release DLL in that successful run had SHA-256 `680455E1787660CD4B8E1672ED3A7B54A07953CE0BFA3F370C5B9A37A45D32BE`. A subsequent guard also rejects a Map that becomes ready only after the deadline. That final source revision built as Release DLL `7FA146FBB82B4672B2C140DCE15ED16B5DDCFE1E53039EE141A58D373D39F338`, but the deadline-after-success branch has not been exercised in Portable OBS.

In the successful first instance, 645 callbacks produced 642 consumed staging frames, three queued frames at destruction, and 636 packets returned through callbacks. Ten Map attempts were injected. Seven additional attempts occurred during the one full-queue wait. Six consumed frames had no packet returned before destruction, separate from the three inputs still in staging. The recording and saved replay passed HEVC/four-AAC-track checks. Every displayed luma ID and sampled U/V value matched source PTS. The recording contained 420 video packets and 419 displayed frames. The saved replay contained 601 packets and 601 displayed frames. One display tick was absent in the recording. This run demonstrates recovery from a short simulated readiness delay, not lossless stop-tail delivery or GPU-load headroom.

A separate experimental attempt returned success while dropping the newest input whenever the staging queue was full. Its output failed FFmpeg HEVC decoding with missing-reference/POC errors after the corresponding input PTS gaps. That branch was removed. A skipped input cannot be treated as a no-packet encode result because OBS advances the encoder PTS regardless. Preserving valid compressed timing would require a proven gap and recovery policy. The 991d94b prototype preserved FIFO inputs and failed the callback if the oldest slot remained unavailable after 16 ms. The current runner uses a configurable 100 ms full-head test guard by default. Neither wait is a production failure threshold.

### Replay stop and restart comparison

The same paced runner accepts `STAGE_ENCODER_ID`, `STAGE_ADAPTER_ID`, `STAGE_OBS_ROOT` and `STAGE_IDLE_SECONDS`. The comparison was limited to one recording with shared replay and a replay stop/restart. No game or 3DMark ran. HAGS stayed enabled, render was B580, outputs used 1440p60 HEVC ICQ 28, two B-frames and four AAC tracks. On the official QSV and frozen plugin controls, a 5 second post-stop idle allowed a new replay session. Each saved file set passed file structure, timestamps and audio-track validation. The frozen DLL remained SHA-256 `9AF41D81BD5A7B8FD0C1489643A701E548F51853CCEA4754433612EA15D8524F` and logs confirmed B580 rendering plus B580 texture encoding.

With zero post-stop idle, `StartReplayBuffer` did not become active within 10 seconds on either official QSV or the frozen same-adapter plugin. This confirms an immediate-restart failure on both controls in this test arrangement, though it does not establish which component owns it. A zero-idle cross-adapter run has not yet been measured. With a 5 second idle, cross-adapter's first instance completed, but its restarted instance hit a real staging Map still-drawing condition that exceeded the then-configured 16 ms wait and OBS stopped replay. Official QSV's 5 second control produced valid files but the test helper did not observe process exit within its 15 second shutdown budget and returned `-999`. Its exact Portable OBS PID was terminated by that helper after the timeout. That process-exit observation is inconclusive and distinct from the verified media.

These results did not make the 991d94b prototype ready for a high-load comparison. The subsequent schedule comparison and paced sustained run are recorded below.

Reproduce the deterministic run from the repository root after applying the Portable/native-update/order patches described above and copying the current trial headers into the sandbox source. Set `STAGE_FORCE_NOT_READY=10` and `STAGE_ORDER=11`, then run `python experiments/cross-adapter/run_paced.py`. For a control, set `STAGE_ENCODER_ID=obs_qsv11_hevc` and `STAGE_OBS_ROOT` to a clean official Portable OBS copy, or set `STAGE_ENCODER_ID=obs_qsv_ma_hevc_texture`, `STAGE_ADAPTER_ID=pci:8086:e20b:21151ef7@0000:03:00.0` and point `STAGE_OBS_ROOT` to the frozen plugin Portable copy. `STAGE_IDLE_SECONDS=0` exercises immediate restart. The default is five seconds. Machine logs, media and trace remain under `_sandbox/`.

## Synchronous and delayed staging schedules

The prior deadline check ran after `consume()`, which included upload and VPL work. That could report a Map timeout after successfully submitting an input and obtaining a packet. The experiment now checks only repeated `WAS_STILL_DRAWING` results while the full FIFO head is unavailable. Once Map succeeds, its readiness time is recorded and encoding/packet delivery completes without a later deadline rejection. The full-head wait budget is configurable with `STAGE_FULL_WAIT_MS`; it is a test guard and does not define a production failure threshold. The default in the runner is 100 ms. The trace cap of 2048 rows now limits only diagnostic output. Callback, consumed-frame, returned-packet and tail totals continue counting after the cap, so the trial itself does not stop when a trace file reaches its limit. `STAGE_TRACE_EVERY` samples rows for longer runs.

Three schedules share the same source keyed copy and target VPL backend. `sync` uses one staging slot and blocking read Map after each submitted copy. `fixed` also uses one slot but consumes the previous callback's copied frame before submitting the current one. It gives one frame of overlap with a fixed one-frame delay. `fifo` retains the three-slot ring, immediate nonblocking Map and oldest-first queue. These are experiment controls, not product modes.

Reproduce a schedule with `STAGE_SCHEDULE=sync`, `fixed` or `fifo`, `STAGE_CYCLES=1`, `STAGE_TRACE_EVERY=1` and `STAGE_IDLE_SECONDS=5`, then run `python experiments/cross-adapter/run_paced.py`. The runner defaults the test wait guard to 100 ms for a trial encoder; set `STAGE_FULL_WAIT_MS` explicitly to compare another guard. For the recorded Smart Replay Mover approximation set `STAGE_SMART_MOVER=1`, `STAGE_IDLE_SECONDS=0` and `STAGE_CYCLES=2`. For a long paced run set `STAGE_RECORD_SECONDS` and raise `STAGE_TRACE_EVERY` to control trace size. The output still records exact aggregate counts, while source-content comparison is reported only when sampled PTS coverage supports it.

One paced 1440p60 Portable OBS run per schedule used B580 rendering, UHD 770 HEVC ICQ 28, two B-frames and four AAC tracks. All runs reported zero OBS output skips and zero render skips. Files passed HEVC and four-track audio validation. Short runs compared every displayed luma marker with source PTS and sampled dynamic U/V, with zero sampled chroma error. Host-side callback measurements were:

| Schedule | callbacks | callback median / P99 / max | staging Map median / P99 / max | stop tail | saved display slots missing |
|---|---:|---:|---:|---:|---:|
| sync | 640 | 5.33 / 11.16 / 14.08 ms | 3.14 / 8.78 / 9.93 ms | 0 | 1 in recording, 0 in replay |
| fixed | 647 | 2.83 / 5.24 / 7.41 ms | 0.003 / 0.01 / 0.02 ms | 1 | 0 in recording and replay |
| fifo | 644 | 2.90 / 6.29 / 8.67 ms | 0.002 / 0.007 / 0.05 ms | 2 | 0 in recording, 2 in replay |

The fixed schedule lowers measured callback occupancy in these single runs and keeps the staging queue at depth one, while leaving one source frame unsubmitted at stop. It is not a steady-state catch-up queue. The FIFO run did not exercise a full-queue wait and ended with two slots pending. Differences in missing saved display slots are observations from separate short files and are not attributable to schedule from one sample each. None of these schedules provides a packet-drain callback during OBS encoder destruction.

A separate 38-second fixed-schedule Portable run recorded 2505 callbacks and 2504 consumed source frames. At 60 FPS, the 2048-row trace cap was reached, while OBS continued recording and replay without encode or render skips. The output decoded and timestamped successfully. Sampling every second callback produced 1253 trace rows and preserved aggregate callback, consumed-frame and packet totals. Content checks must identify when trace coverage is too sparse for per-frame source matching; decoder and timestamp validation remain valid for the entire file. The sampled run contained one 38.951 ms host staging Map, with a 41.671 ms maximum callback. The paced OBS counters still showed zero skips. This is a real host wait observation, but does not identify whether the delay came from copy submission, GPU scheduling/execution, resource residency or CPU scheduling. No GPU trace was taken. It shows why frame cadence alone is not a principled failure threshold and why one API's CPU time is not full-chain completion time.

### Smart Replay Mover timing

The installed Smart Replay Mover v2.21.1 sequence is event-driven. On `REPLAY_BUFFER_SAVED`, it measures the saved file and waits `clamp(floor(2000 + sqrt(sizeMB) * 150), 2000, 15000)` milliseconds before requesting stop. It starts the 5 second safety timer only after requesting stop. On `REPLAY_BUFFER_STOPPED`, it cancels that timer, waits 500 ms, then starts Replay Buffer. Two seconds later it verifies active state, retrying up to three times at two-second intervals. If no stopped event arrives within five seconds, it force-starts as a fallback and verifies. At OBS launch it separately schedules auto-start after five seconds. [Smart Replay Mover v2.21.1 release](https://github.com/SlonickLab/Smart-Replay-Mover/releases/tag/v2.21.1)

The paced runner's `STAGE_SMART_MOVER=1` approximates the post-save size delay, waits for OBS's Stop log, then waits 500 ms before the next start. It does not receive the frontend STOPPED event or implement the safety/retry timer as an OBS script would. A two-cycle Portable run completed both starts and saved files with the fixed one-frame schedule, with zero OBS encode/render skips. Both destroyed encoder instances still had one unsubmitted staging frame. This demonstrates that a production-like delay sequence can restart the output, but it does not prove the delay itself is required or that the pending source tail has been delivered.

The WebSocket path waits until the saved MP4 becomes stable before issuing stop. That filesystem condition is not the same event as `REPLAY_BUFFER_SAVED`. The Smart Replay Mover script explicitly keys restart scheduling to that frontend event, then waits adaptively before stopping. Its output stop is also a frontend lifecycle transition, not a request to the video encoder to drain arbitrary staged inputs. The same zero-wait immediate restart failed on official QSV and frozen same-adapter controls, so that boundary remains shared OBS behavior for now. A true Smart Replay Mover event reproduction should use a small temporary OBS Lua test script in the Portable profile, observe SAVED/STOPPED/STARTED events, and apply the same size delay and 500 ms restart. Do not copy or alter the daily OBS script for the experiment.

### Scheduling conclusion before the Time Spy pair

The simple one-frame delayed schedule is a useful next comparison candidate because one paced run reduced the callback's P99 and maximum relative to immediate synchronous staging and avoided a three-slot FIFO. Its stop tail is explicit and bounded at one source frame. The fixed delay does not protect against a source Map that remains unavailable for a long time; it blocks the OBS GPU encode thread until that resource is readable. The 38-second run's 38.951 ms Map establishes that such a stall occurred once in the tested synthetic workload, even though OBS counters remained clean. Under game load, it could hold the OBS texture queue and needs a real workload control before acceptance.

No production queue policy or time limit is selected. Before a coordinated Time Spy or game comparison, repeat the fixed schedule with trace sampling and counters active for a longer Portable run, verify bounded slot/tail accounting, and add event-driven save/stop/restart observation. Keep the official QSV and frozen B580 texture controls available for lifecycle comparisons. If the fixed schedule sustains 60 FPS with manageable callback occupancy and correct output, it can serve as the first simple cross-adapter load-test prototype. A sustained or recurrent long Map wait, queue growth, or output discontinuity would justify comparing a different completion mechanism. D3D12 shared heaps/fences, shared buffers, D3D11/D3D12 interop and target-local VPL import remain independent candidates and are not ruled out by these Staging results.

## Time Spy screening build and preflight

Research source 82b4d12 on the c784435 production base, using the portable, native-update and order-control patches and current trial headers. Release x64 Ninja, MSVC 14.52.37025, /O2 /Ob2 /DNDEBUG, BUILD_TESTS=OFF, pinned OBS and VPL sources and sandbox import libraries. The actual B process loaded SHA-256 E854548A25A50BFC7208AF0A51A48C0E4BE4BDCE7D25FAB97473329BAE01D7FC from `_sandbox/cross-adapter/timespy/plugin/plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll`. The paired profiles use the previous Time Spy scene, replay-only output, 1440p60 NV12 limited, ICQ28, two B frames and four AAC tracks. Group A uses official B580 texture QSV. Group B uses B580 staging, one fixed-delay slot and direct UHD 770 upload, with pre-preparation off.

The collector records UTC OBS counts once per second. On destruction the bridge writes host wall-time distributions, exact maxima and inclusive threshold counts over successful callbacks, independently of the 1:60 trace and its row cap. For this build the Map and backend distributions include the initial callback as a zero-work observation. Percentiles are bin edges (100 µs below 10 ms, 1 ms thereafter, saturated at 100 ms). The bounded event list retains up to 64 qualifying calls by callback duration, with staging PTS. Handle recurrence counts successful handoffs in the preflight, but does not time renderer reacquisition. The callback measurement covers bridge processing; OBS profiler covers the outer encode operation. GPU execution and residency are unmeasured. Per-call thread CPU timing showed roughly 15.6 ms accounting granularity and was removed.

Both tray preflights saved decodable HEVC replay with four AAC tracks and exited normally. A recorded 541 packets and B recorded 542 in the saved file. B reported 582 callbacks, 581 Map attempts/consumed frames, 575 returned packets, one pending input and six accepted inputs without a returned packet at destruction. Maximum Map was 12 µs and maximum bridge call 3827 µs. A separate dynamic fixed-schedule check matched decoded luma IDs and sampled U/V at every displayed PTS, with one absent replay display slot. An initial official preflight used a missing output directory and opened a modal; the runner now redirects the cloned profile to its newly created run directory before launch. No benchmark results follow from these preflights.

Use the prior result package workload events to align GT1/GT2 with OBS counter deltas, game capture hook coverage, HWiNFO timestamps and replay motion samples. Compare common captured intervals where hook boundaries differ. Analyze scores and sampled FPS alongside both render and output denominators. A/B changes encoder hardware, implementation and transfer path together. A frozen same-adapter control is available if attribution requires another test.

### Full Time Spy paired screen, 2026-12-12

One full default run per condition, official A first. Both used the above configuration, elevated tray OBS, game capture, replay only, HAGS enabled and continuous HWiNFO. Logs confirmed B580 rendering, official texture input for A and explicit UHD 770 D3D11/VPL API 2.15 for B. A reported HEVC Main, ICQ 28, normal latency, 2-second keyframes and two B frames. B requested ICQ 28 and reported negotiated ICQ, TU4, VDENC, AsyncDepth 4, no lookahead, GOP 120 and RefDist 3. Neither process profiler showed the OBS ordinary-frame download path. Recordings and raw sensor/result packages remain in the sandbox. The [analysis script](../../../experiments/cross-adapter/analyze_timespy.py) reads the two result packages, UTC OBS samples, local-time sensor CSV, logs and saved media. Invoke with the pair directory and FFmpeg executable.

| Observed | Official B580 | B580 staging → UHD 770 |
|---|---:|---:|
| Graphics score | 14587 | 13989 |
| GT1 / GT2 average FPS | 94.86 / 83.79 | 90.92 / 80.41 |
| GT1 sampled FPS P10 / median / P90 | 85.71 / 93.14 / 106.06 | 82.52 / 88.67 / 101.45 |
| GT2 sampled FPS P10 / median / P90 | 62.50 / 89.11 / 102.44 | 60.19 / 85.31 / 97.56 |
| GT1 render and encode skipped / respective slots | both 0/3424 | both 0/3424 |
| GT2 render and encode skipped / respective slots | both 0/4325 | both 0/4326 |
| Whole-process graphics thread P99 / max (ms) | 1.723 / 33.149 | 2.207 / 41.191 |
| Whole-process GPU encoder frame P99 / max (ms) | 3.296 / 18.320 | 7.318 / 21.534 |
| B580 median board power GT1 / GT2 (W) | 191.58 / 190.99 | 183.65 / 182.83 |
| B580 median D3D utilization GT1 / GT2 (%) | 97.5 / 98.7 | 97.2 / 97.5 |
| UHD median media engine GT1 / GT2 (%) | 0 / 0 | 58.5 / 55.8 |

Graphics score was 4.10% lower in B. Both captured all of GT1. GT2 hook succeeded 7.48 s into A and 10.21 s into B. Over the common captured part of GT2 (10.21–73.08 s), median sampled FPS was 90.48 / 86.96. Counter denominators use the first and last one-second samples inside each workload. Whole-output encoding skips were 1/27683 and 2/21740 respectively. Whole-process profiles include different lengths of idle capture. HWiNFO had 29/36 and 29/37 samples within GT1/GT2 respectively. Median B580 clock was 2900 MHz throughout all four windows. Sensor medians cannot resolve short scheduling stalls or identify the limiting GPU engine.

B completed 21741 callbacks, 21740 Map/consumes and 21734 packet returns. The remaining one staging frame and six accepted frames without returned packets are distinct stop boundaries. Eleven source handles recurred. Over the entire session, Map was at least 1/4/8 ms on 115/56/46 calls, maximum 15.389 ms. Full bridge callbacks exceeded or equaled 8/16 ms 180/89 times, maximum 21.532 ms. No callback reached 33 ms. Source open/validate, acquire and key return reached 15.434/14.723/14.172 ms respectively. Copy submission reached 1.965 ms. Native target upload reached 15.478 ms with 13 calls at least 8 ms. These host intervals include CPU scheduling. No GPU completion trace or experiment isolating Map established the cause of the score difference.

Both outputs saved and exited normally. Full HEVC and four AAC stream decode, DTS monotonicity and per-stream PTS uniqueness passed. A/B saved 27631/21689 video packets over 460.517/361.483 s. Whole-file sizes (138459937/258865296 bytes) include different idle durations. At nominal GT1 +30 s and GT2 +40 s, each three-second window had 180 packets and zero identical adjacent downscaled luma pairs out of 179. Approximate video payload rates in those windows were 3.97/14.83 Mbps for A and 14.53/27.88 Mbps for B. The windows align by replay start log and workload elapsed time, without frame-exact reference matching. The bitrate difference warrants a controlled source/quality comparison; these checks establish neither equal visual quality nor uninterrupted capture across the transitions.

Result package SHA-256 A 722b7b64a3ab2479cc2d60c9ff49433a6f02de184143a4655f7e7c0e366e1369, B 05f219b4430ebc94056441facff00ea5493f51b1be59e3f933d528fe95b51af3.

This pair preserved OBS continuity in the measured graphics windows while reducing game throughput. Historical raw delivery produced extensive render misses, a different observed symptom. Historical same-adapter results are from a separate batch. Keep this binary as the cross-adapter comparison point. A reversed-order pair would test repeatability if needed. Take the staged route forward for baseline integration. A separate shared-buffer and fence probe can compare synchronization and host traffic once it demonstrates dynamic NV12 through both D3D11 endpoints. Surface import still needs physical-device compatibility evidence. Deeper staging buffers have no demonstrated benefit for this result.

### Same-input ICQ attribution

**Finding.** The large HEVC payload difference followed the selected Intel adapter and its runtime even when a single executable supplied identical NV12 bytes, timestamps and encoder configuration to both devices. The numeric ICQ request survived negotiation on each device. This establishes a device-dependent operating point for these two scenes and driver versions. Separating silicon, firmware and driver decisions would require additional controls.

#### Original replay windows and scene matching

The full-load pair above compared official B580 texture (A) with the B580 → UHD 770 bridge (B). Use the logged replay start and the result package workload clock to seek each MP4. For each 3 s window, compare A against B at every integer frame offset within ±180 frames. Downscale to 48×28 grayscale with area filtering and minimize mean absolute pixel difference over every 15th frame of the 180. Both windows matched best at zero shift. Independent matches at frame indices 0, 45, 90, 135 and 179 gave B offsets of −1/−1/0/0/0 frames for GT1 and 0/0/0/0/+1 for GT2. The runs show closely matched animation progress; small changes in captured pixels, render cadence and GOP phase are possible.

| Workload interval | A / B replay seek at start of short window (s) | A / B video Mbps | B/A |
|---|---:|---:|---:|
| GT1 [30,33) s | 286.197660 / 118.326375 | 3.967 / 14.530 | 3.66 |
| GT2 [40,43) s | 369.330179 / 202.708471 | 14.829 / 27.875 | 1.88 |
| GT1 [15,55) s | | 3.519 / 10.897 | 3.10 |
| GT2 [15,55) s | | 11.446 / 21.064 | 1.84 |

Sum video packet sizes selected by presentation time in each half-open interval, multiply by eight and divide by seconds and 10⁶. Both recordings contained 180 packets per short window and 2400 per long window. Audio, MP4 overhead and idle recording time are excluded. The longer windows reduce sensitivity to individual keyframes.

#### Identical-input control

Decode the two short windows **from B alone** to packed NV12, 2560×1440, 8-bit 4:2:0, 60 fps. Each input is 995328000 bytes. The probe reads the very same file twice, supplies the same strides and PTS 0–179 and starts a fresh encoder per invocation. The production raw-frame fill and VPL submission code handles both adapters. There is no OBS callback, cross-adapter readback or bridge upload in this control. Each invocation drained 180 packets for 180 frames. The reference is a decoded, previously compressed UHD replay; the measured distortion is the additional re-encode error.

B580 used driver 32.0.101.9261 and runtime API 2.17; UHD 770 used 32.0.101.7095 and API 2.15. On both, the input and output structures of the successful Query reported ICQQuality 28, and GetVideoParam after Init returned 28. Both reported HEVC ICQ, TU4, LowPower ON, AsyncDepth 4, LookAheadDepth 0, GopPicSize 120, GopRefDist 3, IdrInterval 1, NumRefFrame 3, BRefType 2 and NumSlice 1. Readback applies to the isolated plugin backend. The original official OBS log reported ICQ 28 at the settings layer.

| Common input | Target | Drained HEVC bytes | Mbps | PSNR vs input, all Y/U/V samples (dB) |
|---|---|---:|---:|---:|
| GT1 | B580 | 1413560 | 3.769 | 40.82485 |
| GT1 | UHD 770 | 4299057 | 11.464 | 44.09627 |
| GT2 | B580 | 4820842 | 12.856 | 40.97934 |
| GT2 | UHD 770 | 8412416 | 22.433 | 43.44959 |

The resulting UHD/B580 rate ratios are 3.04 and 1.75. UHD used more bits and reproduced the decoded input more closely on both samples. A comparison at equal quality needs multiple operating points on a common reference. PSNR here measures sample error and does not establish subjective quality, speed, or a general compression-efficiency ranking.

**Metric correction.** The earlier mixed-input FFmpeg filter invocation in commit 677bac6 reported 40.33/43.10 and 38.55/39.80 dB. For the table above, first decode the elementary stream to NV12 in display order and check its byte length. Compare frame n with reference frame n directly: PSNR = 10 log10(255² × sample count / sum of squared byte differences). The four sums in table order are 5352564893, 2520113365, 5165500768 and 2924745160; each denominator for mean squared error is 995328000 samples. An independent FFmpeg comparison of the two raw streams at identical frame rates agreed. The correction affects the distortion figures only.

#### Independent backend check

The earlier official B580 / frozen plugin B580 pair in [report 08 §12](../same-adapter/08-same-adapter-texture-architecture.md) yielded **3.387 / 3.366 Mbps** (GT1) and **8.414 / 8.474 Mbps** (GT2), selecting video packets over workload seconds [15,55). These were separate benchmark runs on one adapter. Their within-pair differences were below 1% in both windows. Together with the same-executable control this supports adapter/runtime-dependent ICQ behavior as the main explanation for the observed split. The historical pair supplies a backend cross-check; it supplies no exact causal percentage for the later live A/B pair. The replay comparison does not establish the cause of the Graphics Score change.

#### Reproduction and artifact identity

Use the [probe source](../../../experiments/cross-adapter/icq-compare.cpp) and the [two diagnostic prints](../../../experiments/cross-adapter/icq-readback.patch) on a sandbox export of c784435. Build the experiment's Release backend dependency as described above. From an x64 MSVC developer prompt compile the probe, patched src/vpl-encoder.cpp and src/vpl-runtime.cpp with /O2 /MD /EHsc /std:c++17 /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN, include the exported src and pinned libvpl api, and link the built vpl.lib plus d3d11, dxgi, dxguid, cfgmgr32, advapi32 and ole32. Actual probe binary SHA-256 was D0746A37379AC1039DD272ABED50B3B522FE3EF676915D0ABF28B92A96D5BB1C. Raw artifacts stay local in _sandbox/cross-adapter/icq and _sandbox/cross-adapter/timespy. FFmpeg build N-129746-g840e827cc0-20261209 was used.

Example for GT1 in the sandbox, with the B replay path supplied as $replay. Repeat with seek 202.708471 for GT2, retaining each elementary stream under a distinct name. The example executable name matches the original local build.

```powershell
ffmpeg -v error -ss 118.326375 -i $replay -an -frames:v 180 -pix_fmt nv12 -f rawvideo gt1.nv12
.\compare.exe B580 gt1.nv12 gt1-b580.hevc
.\compare.exe 770 gt1.nv12 gt1-770.hevc
ffmpeg -v error -i gt1-b580.hevc -pix_fmt nv12 -fps_mode passthrough -f rawvideo decoded.nv12
ffmpeg -f rawvideo -pixel_format nv12 -video_size 2560x1440 -framerate 60 -i gt1.nv12 -f rawvideo -pixel_format nv12 -video_size 2560x1440 -framerate 60 -i decoded.nv12 -filter_complex "[1:v][0:v]psnr=shortest=1" -f null NUL
```

| Local artifact | SHA-256 |
|---|---|
| A replay, Replay 2026-12-12 00-43-51.mp4 | 665d0b2076ad558beed62f6042481129c2aea47be324e0e0e3d88dd88bb3ef6f |
| B replay, Replay 2026-12-12 00-50-38.mp4 | 4181694dd6aa1b9fb710b200dc547e7b8af0962c74e0d90d876d987dc53ec715 |
| GT1 common NV12 input | 424440cbc41af229743512a9e76d5802a72df4a598667ab767e9ad556309805e |
| GT2 common NV12 input | 3d0ca716e8599ca81c7bb94a06653cef666fd69a5500e0d3293437b8b38c8843 |
| GT1 B580 HEVC | abb389e87b47629c5f8c27ae9b678bf3eef08ff2c3d77cf93df3620856fb85f1 |
| GT1 UHD HEVC | 6daa148210a427b90e67eead84010536c48322151d5cf6a2f47fcfef8d48b014 |
| GT2 B580 HEVC | f9bf01b7147d09e86e5c875780716f9b9d2f63d534ee98ab42517747caf28bc1 |
| GT2 UHD HEVC | 5f9e82c654cf8aed26868fa28252be36bb8c6ff532d97cb8b74a66a9c4f59de0 |

## Frontend replay events on the frozen cross-adapter DLL

One Portable OBS 33.0.3 process, HAGS on, synthetic moving NV12 marker, replay only, HEVC ICQ 28, four AAC tracks, 18000 s / 9999 MiB limits. Starting the buffer and requesting two saves used WebSocket. After each actual frontend SAVED the Lua fixture looked up the saved file size and scheduled stop using the v2.21.1 size-dependent delay. Actual STOPPED scheduled restart after 500 ms, then a 2 s timer verified active state. The fixture models the upstream 5 s safety timer and up to three retries. It omits file moves, duplicate-save rules, game detection and other script services. [Fixture](../../../experiments/cross-adapter/replay-events.lua) · [Upstream control flow](https://github.com/SlonickLab/Smart-Replay-Mover/blob/c81aa4465d71eb9bf54b97774ac3abad62c05d09/Smart%20Replay%20Mover.lua#L6291-L6510)

| Cycle | Saved bytes | Scheduled delay to stop | STOPPED → start request / STARTED | Video packets / seconds | Each AAC track (s) |
|---|---:|---:|---:|---:|---:|
| 1 | 1,405,779 | 2173 ms | 510 / 700 ms | 247 / 4.116667 | 4.096 |
| 2 | 2,333,157 | 2223 ms | 508 / 708 ms | 358 / 5.966667 | 5.952 |

Both cycles reached verification without safety timeout or retry. Both MP4s passed full stream decode, timestamps, track count and durations. These two files did not undergo a separate frame-marker comparison. At the three final stops, callbacks / prior frames consumed / packets returned were 402/401/395, 521/520/514 and 124/123/117. Each ended with one occupied staging slot and six accepted frames without a returned packet. The unprepared first instance recorded a 453.311 ms first target update, about 513 ms in its callback and OBS encoding skips of 34/402 over the instance. The two later stops had no encoding-skip line. OBS exited normally with zero reported memory leaks. This run supplies event ordering and fresh cold-start evidence. It does not measure gameplay, a near-capacity save, or long-running stability.

To reproduce with the isolated screening DLL and marker generated by the paced trial, run the following from the repository root. The runner writes disposable profiles in the supplied Portable copy. The original run used fixed schedule and three unprepared instances. Raw outputs are in `_sandbox/baseline-review/events-1797012333037086800/` and the dedicated stage Portable log `2026-12-12 02-05-33.txt`. [Runner](../../../experiments/cross-adapter/run_replay_events.py)

```powershell
python -B experiments/cross-adapter/run_replay_events.py _sandbox/stage-portable/obs 'pci:8086:a780:d0001458@0000:00:02.0'
```

For interpreting the same-input ICQ control, external HEVC results and the effect on replay capacity, see the [rate-control guide](../../guides/rate-control.md).
