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
- **D3D12 shared cross-adapter heap and fences.** Architecturally plausible. Both feature bits are positive, but neither demonstrates NV12 interoperability. Cross-adapter heaps reside in system memory (L0). Use two D3D12 devices, compatible placed resources and cross-adapter fences in both directions before slot reuse. Microsoft's heterogeneous sample uses a row-major texture where supported and a shared buffer plus footprint copies otherwise. For NV12, verify per-plane footprints, pitches, alignment and states; a buffer can avoid dependence on shared planar texture layout. The cross-adapter resource itself cannot be shared across D3D API versions. Budget for local D3D11↔12 resources and synchronization on **both** adapters, moving the OBS source into a bridge and ultimately delivering to the UHD D3D11 encode surface. The source legacy handle and opaque native VPL surface cannot simply be reinterpreted. Consider this probe if target CPU copies or source Map waits demonstrably limit staging, and require dynamic end-to-end decode before selection. [Microsoft shared heaps](https://learn.microsoft.com/en-us/windows/win32/direct3d12/shared-heaps) · [Microsoft sample](https://github.com/microsoft/DirectX-Graphics-Samples/blob/f07dd946f12850a735847a3eff51e1245a2327aa/Samples/Desktop/D3D12HeterogeneousMultiadapter/src/D3D12HeterogeneousMultiadapter.cpp)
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
