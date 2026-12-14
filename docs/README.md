# Documentation · 文档

[English home](../README.md) · [User guide](guides/user-guide.md) · [中文首页](../README.zh-CN.md) · [使用指南](guides/user-guide.zh-CN.md)

## Development / 开发

| Document / 文档 | Language / 语言 |
| --- | --- |
| [Build, test and package on Windows](guides/build-and-test.md) | English |
| [Integration tests: Portable OBS, hardware and streaming](../tests/integration/README.md) | English |
| [Encoder architecture and data flow / 编码器架构与数据流](architecture.md) | 简体中文 |
| [HEVC settings from OBS to the bitstream](guides/encoder-settings.md) | English |
| [Contributing](../CONTRIBUTING.md) | English |

## Performance benchmarks / 性能测试

[v0.1.0 performance baseline (English)](research/benchmark-v0.1.0.md) · [v0.1.0 性能基线（简体中文）](research/benchmark-v0.1.0.zh-CN.md)

Time Spy, individual runs, matched capture windows, encoding settings, bitrate and hardware observations.

## Technical studies / 技术研究

The following studies are written in Simplified Chinese. They describe the implementation choices, experiments and observed results.

| Study / 研究 | Design decision / 设计决策 |
| --- | --- |
| [GPU enumeration, device binding and session management / Intel GPU 枚举、设备绑定与会话管理](research/device-binding.md) | [Device identity and session lifetime / 设备身份与会话寿命](adr/0001-vpl-device-binding.md) |
| [OBS frame delivery and same-adapter texture encoding / OBS 帧交付与同卡纹理编码](research/texture-input.md) | [Texture delivery / 纹理交付](adr/0002-texture-delivery.md) |
| [Cross-adapter NV12 frame delivery / 跨适配器 NV12 帧交付](research/cross-adapter.md) | [Cross-adapter staging / 跨卡 Staging](adr/0003-cross-adapter-staging.md) |
| [Output lifecycle and resource management / 输出生命周期与资源管理](research/output-lifecycle.md) | [Unified HEVC entry / 统一 HEVC 入口](adr/0004-hevc-entry.md) |
| [HEVC rate control and replay duration / HEVC SDR 录制的质量、码率与回放时长](guides/rate-control.md) | [Identical-input comparison / 同源实验方法](../experiments/cross-adapter/README.md#identical-input-comparison) |

## Specifications and history / 规格与历史

- [Adapter selection / 设备选择](../openspec/specs/adapter-selection/spec.md)
- [OBS integration / OBS 接入](../openspec/specs/obs-plugin-integration/spec.md)
- [VPL HEVC encoding / HEVC 编码](../openspec/specs/vpl-hevc-encoding/spec.md)
- [Archived changes / 变更归档](../openspec/changes/archive/)
- [Original research reports / 原始研究记录](https://github.com/YaoG722/obs-qsv-multiadapter/tree/b9aa66e915f5e20513258772e0985bee919ff520/docs/research)
- [Ongoing research / 后续研究议题](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)
