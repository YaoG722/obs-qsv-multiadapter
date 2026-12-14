## 1. OBS contract and backend input boundary

- [x] Add texture-specific encoder registration and create-time render/encode LUID validation while preserving the raw encoder ID.
- [x] Add a D3D11 texture input type to the VPL backend. Validate shared resource format/dimensions and use RAII for opened resource and keyed mutex ownership.
- [x] Refactor frame preparation so raw NV12 copy and texture GPU copy feed the same VPL submission, async task and packet state machine.
- [x] Record surface acquisition wait and encode callback timing with bounded, low-overhead diagnostics.
- [x] Preserve and run deterministic tests for the shared async state machine. COM/keyed-mutex failure cleanup is guarded by RAII and has source-reviewed failure paths.

## 2. Build and hardware validation

- [x] Build optimized Release, run unit tests, and validate OpenSpec strict. Verify incremental MSVC/Ninja header dependency tracking after correcting the localized `/showIncludes` prefix.
- [x] Run OBS-rendered Arc B580 texture encode/decode in isolated Portable OBS. The independent native-surface probe remains the UHD 770 device-local evidence. Verify changing Y/U/V content, monotonic packet timestamps, B-frame decode, and packet continuity.
- [x] Verify persisted UHD selection fails on the B580 render mix in real libobs. Verify null handle and a shared BGRA resource fail in the hardware backend and the original mutex key remains available.
- [x] Run isolated Portable OBS Hybrid MP4, standalone Replay Buffer, shared-encoder, stop-one-output, and sustained texture lifecycle checks.
- [x] Record callback/surface-acquisition observations. Defer the comparable official-QSV workload/performance comparison until a jointly agreed test plan. Do not run game/3DMark or long whole-machine tests in this change.
- [x] Update report 08, README, PR status/body, and test evidence to match the delivered implementation and its measured limits.
- [x] Review the production handoff and aligned surface contract. Verify real NV12 timeout, 1440p and 1080p Portable output, and retire the acquisition counters. Candidate binary and verification limits are recorded in [report 08 §11](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/same-adapter/08-same-adapter-texture-architecture.md).
- [x] Complete the subsequently authorized B580 Time Spy pair. [Report 08 §12](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/same-adapter/08-same-adapter-texture-architecture.md) records the frozen build, capture coverage, per-workload counters and limits of the comparison.
