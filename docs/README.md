# Documentation · 文档

[English home](../README.md) · [User guide](guides/user-guide.md) · [中文首页](../README.zh-CN.md) · [使用指南](guides/user-guide.zh-CN.md)

## 开发与测试

- [Build, test and package on Windows](guides/build-and-test.md) · [Portable OBS, hardware and streaming checks](../tests/integration/README.md) · [Contributing](../CONTRIBUTING.md)
- [一帧视频怎样经过插件](architecture.md) · [OBS settings, VPL negotiation and bitstream verification](guides/encoder-settings.md)
- 正式行为规格分为[设备选择](../openspec/specs/adapter-selection/spec.md)、[OBS 接入](../openspec/specs/obs-plugin-integration/spec.md)和 [HEVC 编码](../openspec/specs/vpl-hevc-encoding/spec.md)。实施过程见[变更归档](../openspec/changes/archive/)。

## 技术研究

| 问题 | 相关设计决策 |
|---|---|
| [两块 Intel GPU，为什么会出现三个适配器？](research/device-binding.md) | [设备身份与会话寿命](adr/0001-vpl-device-binding.md) |
| [普通帧交付在哪里等待？同卡为什么使用共享纹理？](research/texture-input.md) | [纹理和内部表面](adr/0002-texture-delivery.md) |
| [跨卡传递 NV12，为什么只留一帧？](research/cross-adapter.md) | [跨卡 Staging](adr/0003-cross-adapter-staging.md) |
| [输出停止后，帧和资源去了哪里？](research/output-lifecycle.md) | [统一 HEVC 入口](adr/0004-hevc-entry.md) |
| [相同 ICQ 换卡后为什么体积不同？](guides/rate-control.md) | [同源实验方法](../experiments/cross-adapter/README.md#identical-input-comparison) |

需要复核早期数据时，可查阅[原始研究记录和构建身份](https://github.com/YaoG722/obs-qsv-multiadapter/tree/b9aa66e915f5e20513258772e0985bee919ff520/docs/research)。[后续研究议题](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)
