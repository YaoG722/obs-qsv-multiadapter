# Design

## Context

OBS 33.0.3's GPU encode path invokes `encode_texture2` on its GPU encode thread and passes a shared texture handle plus keyed-mutex keys. Official QSV opens the shared resource on its D3D11 device, acquires the supplied key, copies into its encoder surface, and releases the next key. The native-surface probe showed that this machine's VPL runtime accepts D3D11 copies into borrowed native handles for VPL internal NV12 surfaces. It did not exercise OBS handles, OBS keyed mutexes, or callback scheduling.

## Goals / Non-Goals

**Goals:**

- Add a normally routed OBS texture encoder with the least new state possible.
- Reuse the existing VPL-owned surface, task slots, timestamp conversion, packet FIFO, and teardown.
- Measure surface acquisition and callback behavior under a real OBS frame cadence.
- Preserve the P1 raw encoder as an explicit compatibility and comparison choice.

**Non-Goals:**

- Cross-adapter texture transport, external surface import/allocation, new worker threads or queues.
- Codec, bit-depth, HDR, ROI, dynamic bitrate, or output behavior expansion.
- Changes to OBS/libobs, daily OBS, HAGS, Windows settings, or drivers.

## Decisions

- Register a second encoder ID dedicated to texture input. OBS's `OBS_ENCODER_CAP_PASS_TEXTURE` selects the GPU callback path globally for that encoder registration; keeping the existing raw ID avoids implicitly changing P1's established input behavior and provides a direct controlled comparison.
- At texture-encoder creation, compare the selected adapter's physical LUID with the render LUID obtained through OBS's existing adapter enumeration API. Reject a mismatch clearly. This bounds the first texture capability to the same-adapter baseline and avoids pretending the shared-resource mechanism solves cross-adapter transfer.
- Open the OBS shared handle on the selected per-instance D3D11 device for each callback, following official QSV's established ownership pattern. Avoid a handle cache until callback measurements show that per-frame opening is material; a cache would need invalidation across OBS texture-pool resets and introduce additional ownership state.
- Acquire the passed keyed-mutex key, validate the NV12 resource description, obtain the VPL surface's borrowed native texture handle, issue one `CopySubresourceRegion`, and release the passed next key. Do not CPU-map the texture or VPL surface, add a per-frame flush/event wait, or release the borrowed native handle.
- Share the frame submission/state machine by factoring input preparation from the existing asynchronous submission path. Both raw and texture inputs then use the same task slots, BUSY handling, synchronization, bitstream queue, and packet lifetime.
- Keep the plugin D3D11 context and VPL session on the same selected device as today. The existing probe supports no explicit per-frame host wait on the tested driver/runtime; actual OBS correctness and callback behavior remain acceptance gates for this implementation.

## Risks / Trade-offs

- OBS and VPL issue work through different API layers. The probe and official QSV implementation support same-device ordered copies, but the integrated path must verify keyed-mutex handoff and changing-frame output in Portable OBS.
- `OpenSharedResource` and `QueryInterface` per callback add CPU/COM overhead. The official path uses the same pattern; cache only if measurement demonstrates worthwhile savings and reset ownership is specified.
- `GetSurfaceForEncode` can wait under backpressure. Record acquisition duration and in-flight state before considering additional pools or asynchronous queues.
- A selected non-render GPU cannot use this first texture encoder. The existing raw encoder remains selectable for compatibility until a separately designed cross-adapter path exists.

## Migration Plan

No existing encoder ID or stored raw configuration changes. Deploy the new encoder only to `_sandbox/obs-portable/`. Rollback consists of removing the texture encoder registration/package and retaining the raw encoder build. Do not install into daily OBS.
### Reviewed handoff and surface preparation

Validation precedes mutex acquisition. Only non-throwing copy commands run before the single ReleaseSync. Publish OBS's proposed next key only on successful release. A timeout or abandoned mutex is fatal to this encoder. OBS owns resource recreation. Cap the mutex wait at one second within the remaining backend budget. Fill any crop-outside coded area using chroma-aligned edge strips. Aligned input uses one copy. The completed acquisition study is preserved in report 08 §10; use the OBS callback profiler for routine comparisons.
