# B580 → UHD 770 NV12 delivery

## Decision and evidence

Use independent D3D11 staging as the first **comparison prototype**. A 48-frame end-to-end test demonstrated a working bridge from a B580 keyed NV12 texture to the existing UHD VPL backend. High-load performance, queue policy and OBS output lifecycle remain open. The same-adapter control is the frozen Release build from `75df7f7`. [Same-adapter acceptance and timing boundaries](08-same-adapter-texture-architecture.md)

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

- **Direct legacy handle on UHD.** Failed for the OBS-shaped NV12 resource, with a positive same-adapter open control. Report 03's observation stands; its early raw-only route conclusion is superseded. Sharing an NT handle would require a differently created resource and its own interoperability evidence. [Historical experiment](03-experiments-and-findings.md)
- **Independent source-side staging.** Verified including actual target encode and decoded content. Overlap a bounded number of copies with target work. A dedicated worker may reduce callback occupancy but introduces another immediate-context ownership and cancellation boundary. First measure delayed consumption on the existing callback thread. Record full-slot events, outstanding depth, source mutex wait, copy completion, target Map/copy/unmap, packet and PTS delay, and time until OBS can reuse its source. Key release alone does not guarantee the renderer can reacquire immediately under HAGS contention. At 60 Hz a fixed two-frame delay costs about 33 ms; consume oldest ready as soon as practical. Preserve FIFO and account for repeats. Define full-queue and unfinished-tail behavior explicitly before production. OBS destroy cannot deliver arbitrary pending packets. On stop/restart retire old submissions, avoid waiting with an OBS key held, and isolate each instance. Test replay save, shared outputs, stopping the last output and starting again after its stop completes.
- **D3D12 shared cross-adapter heap and fences.** Architecturally plausible. Both feature bits are positive, but neither demonstrates NV12 interoperability. Cross-adapter heaps reside in system memory (L0). Use two D3D12 devices, compatible placed resources and cross-adapter fences in both directions before slot reuse. Microsoft's heterogeneous sample uses a row-major texture where supported and a shared buffer plus footprint copies otherwise. For NV12, verify per-plane footprints, pitches, alignment and states; a buffer can avoid dependence on shared planar texture layout. The cross-adapter resource itself cannot be shared across D3D API versions. Budget for local D3D11↔12 resources and synchronization on **both** adapters, moving the OBS source into a bridge and ultimately delivering to the UHD D3D11 encode surface. The source legacy handle and opaque native VPL surface cannot simply be reinterpreted. Investigate this independently for latency, resource cost, platform coverage and maintenance, including when staging performs well. Require dynamic end-to-end decode before selection. [Microsoft shared heaps](https://learn.microsoft.com/en-us/windows/win32/direct3d12/shared-heaps) · [Microsoft sample](https://github.com/microsoft/DirectX-Graphics-Samples/blob/f07dd946f12850a735847a3eff51e1245a2327aa/Samples/Desktop/D3D12HeterogeneousMultiadapter/src/D3D12HeterogeneousMultiadapter.cpp)
- **VPL ImportFrameSurface / external allocation.** Import describes an external object for a session and requires completion of external synchronization before import. Returned flags distinguish shared and copied imports. No guarantee here grants a UHD session access to B580 allocations. Import may help once a target-local resource exists; weigh an import against one ordinary target-local GPU copy and verify retention through async consumption. An external allocator manages lifetimes without establishing transport. Neither is a first bridge experiment. [Pinned Intel import contract](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxmemory.h)
- **OBS ordinary-frame delivery.** Retain as compatibility and historical workload control. Its render staging/Map and downstream pressure were already measured on this machine. Repeating those tests adds little to the bridge decision. [Report 07](07-timespy-replay-pilot.md)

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

From a fresh sandbox export of c784435, apply the two patches in [the experiment directory](../../experiments/cross-adapter/) with git apply and copy its two .hpp files into the export's src/. Build the normal plugin target in a separate Release directory, pointing VPL_SOURCE_DIR, OBS_SOURCE_DIR and OBS_LIB_DIR at the workspace dependencies. Copy only this DLL into a separate Portable test copy under _sandbox/stage-portable/obs. From the repo root run python experiments/cross-adapter/run_paced.py then python experiments/cross-adapter/check_paced.py RUN_DIRECTORY FFMPEG_EXE. The FFmpeg directory must include ffprobe.exe. Local log, stats, trace, source clip and media are under _sandbox/stage-portable. The timing patch applies only to the instrumented build.

First compare target preparation costs in isolation: first WRITE Map/fill/Unmap without encode, then repeat on the same session and a fresh session; also compare a UHD-local GPU copy into the native surface. A paced trial with explicit pre-start preparation would test whether moving setup removes startup skips and what it costs to start replay. Adding a worker could isolate short target stalls; absorbing a half-second stall at 60 Hz would require roughly 30 frames, about 158 MiB visible NV12, plus latency. It would not remove the work. Establish a bounded tail and full-queue policy before any production decision. The short synthetic run does not predict GPU contention in a game.

D3D12 shared buffers with per-plane footprints, row-major textures, two local interop endpoints and cross-adapter fences remain independent research options. Compare sync handoffs, latency, allocation count and copy cost even if the staged route meets throughput. Separately compare target-local VPL import/shared versus internal native copy with equivalent source data, returned import flags, retained references and decoded output. The Microsoft heterogeneous sample and pinned Intel contract above provide starting points. No route has product acceptance.

## UHD target delivery and startup controls

### Isolated measurement

[target_surface.cpp](../../experiments/cross-adapter/target_surface.cpp) uses one runtime loader, two successively created UHD D3D11 devices, six fresh HEVC sessions, two simultaneously retained distinct internal NV12 textures per session, then revisits both. No B580, OBS, packet submission or encoder worker participates. Build target `target_surface` alongside staging_probe and run it without arguments. Times in [raw host measurements, milliseconds](../../experiments/cross-adapter/target-surface-ms.txt). Each session's first get cost 0.094–0.170 ms. First WRITE Unmap in the four mapped sessions was 0.583, 0.035, 0.039 and 0.039 ms. The largest second-surface Unmap was 0.102 ms. In two native sessions, first UpdateSubresource returned in 1.274 and 1.589 ms; a separate event observation took another 2.334 and 2.076 ms (includes query creation, flush and polling). These settings/host conditions did not reproduce the Portable startup tail. New surface, session and Device alone are insufficient conditions in this experiment.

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

All nine files passed HEVC and four AAC track checks and displayed-marker matching at actual PTS. In recording/first replay/second replay order, displayed frame counts and missing display slots were A 419/601/183 and 1/0/1; B 421/602/183 and 0/2/1; A′ 421/603/184 and 0/1/0. For B and A′ the repeating clip also permitted a match in the earlier session for the restarted replay; lifecycle logs identify the instance. All six pre-stop render skip samples were zero. Each instance left one staging slot and six submitted-but-undelivered packets at destruction. The one-submit-per-callback lag and full-slot rejection before ready-head consumption remain unchanged. Use official and frozen same-adapter controls before attributing immediate restart failures, missing saved display slots or backend/output tails to transport.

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

**Queue experiment.** Before the full-queue change, an initial off→on process had 22/0 encoding skips; on its first instance unsuccessful readiness probes at input PTS 0 and 41 left two input frames at stop. The subsequent on→off attempt aborted during the first instance with bounded trial capacity reached, both shared outputs stopped and StopRecord returned 501. The old guard rejected before probing the oldest slot. Its readiness at that particular failure is unknown. The revised guard attempts the FIFO head once when full, reuses the released slot on success, and reports still-drawing if full after the attempt. Both measured processes completed. They did not exercise entry with three outstanding slots; the full-entry rescue still needs a deterministic test. In process 1's rebuilt instance, a second unsuccessful Map at PTS 133 persisted as one extra slot of delay until stop. No production queue policy follows from passing these runs.

OBS calls encode_texture2 once for this encoder and dispatches at most one returned packet, then propagates the key and handles repeated texture slots. The backend similarly returns at most one pending packet per submit. Consuming two ready inputs per callback can move backlog into pending compressed packets; it cannot return two packets through the same ABI. Destroy provides no final packet return channel. Next compare pending staging count, accepted input PTS, delivered packet PTS and saved display PTS across the frozen same-adapter and official QSV controls before choosing catch-up, tail or restart semantics. Retain independent D3D12 sharing/fence, interop, shared-buffer and VPL import candidates. [Pinned OBS GPU encode loop](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c#L145-L205)
