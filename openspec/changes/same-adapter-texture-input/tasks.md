## 1. OBS contract and backend input boundary

- [x] Add texture-specific encoder registration and create-time render/encode LUID validation while preserving the raw encoder ID.
- [x] Add a D3D11 texture input type to the VPL backend. Validate shared resource format/dimensions and use RAII for opened resource and keyed mutex ownership.
- [x] Refactor frame preparation so raw NV12 copy and texture GPU copy feed the same VPL submission, async task and packet state machine.
- [x] Record surface acquisition wait and encode callback timing with bounded, low-overhead diagnostics.
- [x] Preserve and run deterministic tests for the shared async state machine. COM/keyed-mutex failure cleanup is guarded by RAII and has source-reviewed failure paths.

## 2. Build and hardware validation

- [x] Build optimized Release, run unit tests, and validate OpenSpec strict. Verify incremental MSVC/Ninja header dependency tracking after correcting the localized `/showIncludes` prefix.
- [x] Run OBS-rendered Arc B580 texture encode/decode in isolated Portable OBS. The independent native-surface probe remains the UHD 770 device-local evidence. Verify changing Y/U/V content, monotonic packet timestamps, B-frame decode, and packet continuity.
- [ ] Verify an explicitly persisted mismatched adapter and malformed texture descriptor/handle fail clearly without COM/mutex ownership errors. The create-time LUID mismatch was observed during initial routing diagnosis, but the full negative-input matrix remains pending.
- [x] Run isolated Portable OBS Hybrid MP4, standalone Replay Buffer, shared-encoder, stop-one-output, and sustained texture lifecycle checks.
- [x] Record callback/surface-acquisition observations. Defer the comparable official-QSV workload/performance comparison until a jointly agreed test plan. Do not run game/3DMark or long whole-machine tests in this change.
- [ ] Update report 08, README, PR status/body, and test evidence to match the delivered implementation and its measured limits.
