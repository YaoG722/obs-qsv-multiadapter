# Proposal

## Why

P1 established a verified raw NV12 HEVC path, while the accepted product direction requires normal GPU texture input when OBS renders and encodes on the same Intel adapter. The isolated VPL probe supports a small implementation using OBS's texture callback and VPL-owned encode surfaces, so the path can now be validated end to end against official QSV.

## What Changes

- Add a distinct OBS HEVC texture encoder ID while preserving the P1 raw-frame encoder ID and behavior.
- Accept OBS NV12 shared textures only when the selected VPL adapter LUID matches OBS's render adapter LUID.
- Acquire and release OBS's keyed mutex, copy the texture into an internal VPL encode surface, then use the existing asynchronous task and packet pipeline.
- Validate texture format, dimensions, resource ownership, frame ordering, recording, and replay in isolated Portable OBS.
- Record callback and VPL surface-acquisition delay evidence for the actual queue/backpressure policy.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `obs-plugin-integration`: Add a same-adapter NV12 texture encoder while keeping the existing raw encoder available and unchanged.

## Impact

The change affects OBS encoder registration and callbacks, the shared VPL HEVC backend input boundary, locale strings, tests, and the isolated verification workflow. It adds no dependency, does not modify libobs, and does not implement cross-adapter texture transport.
