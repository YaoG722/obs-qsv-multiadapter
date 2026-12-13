# 文档与研究索引

[English home](../README.md) · [中文首页](../README.zh-CN.md) · [Recording guide](guides/recording.md) · [录制与回放指南](guides/recording.zh-CN.md)

## 开发与验证

- [构建、测试和打包](guides/build-and-test.md) · [真实 OBS 集成测试](../tests/integration/README.md)
- [HEVC 编码架构](architecture.md) · [OBS 配置、VPL 参数和码流验证](guides/encoder-settings.md) · [码率控制与同源画质比较](guides/rate-control.md)
- 正式规格涵盖[设备选择](../openspec/specs/adapter-selection/spec.md)、[OBS 集成](../openspec/specs/obs-plugin-integration/spec.md)和 [VPL HEVC 编码](../openspec/specs/vpl-hevc-encoding/spec.md)。另见[规格变更与归档](../openspec/changes/)和[贡献指南](../CONTRIBUTING.md)。

## 设计决策与验证记录

- [设备绑定](adr/0001-vpl-device-binding.md) · [同卡纹理](adr/0002-texture-delivery.md) · [跨卡 Staging](adr/0003-cross-adapter-staging.md) · [统一 HEVC 入口与旧配置](adr/0004-hevc-entry.md)
- [生产候选验证](research/cross-adapter/production-candidate.md)记录硬件、驱动、回放、资源占用、游戏测试和已知限制。[PR #6 验收记录](../openspec/changes/archive/2026-12-13-integrate-cross-adapter-staging/tasks.md) · [后续研究方向](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)

## 按问题查研究原件

| 研究主题 | 原件和阅读顺序 |
|---|---|
| 平台与最初选型 | [01 环境、驱动与工作流](research/foundations/01-environment-and-baseline.md)；[02 固定上游源码审计与方案核实](research/foundations/02-ecosystem-and-code-audit.md)；[03 双卡枚举、表面和生命周期实验](research/foundations/03-experiments-and-findings.md)；[04 当时的候选路线与约束](research/foundations/04-architecture-options-and-roadmap.md)。04 的路线顺序是早期判断。 |
| 普通帧为何在功能验证后退出主线 | [05 P1 后端、宿主、录制与 52 轮对照](research/raw/05-p1-verification-report.md)；[06 构建纠偏、异步后端与低负载复测](research/raw/06-p1.1-architecture-assessment.md)；[07 游戏捕获与空 Raw consumer 的 E/F 实验](research/raw/07-timespy-replay-pilot.md)。三组材料回答功能、工程开销与高负载连续性三个不同问题。 |
| 同卡交付 | [08 原生表面探针、OBS 集成与阶段验收](research/same-adapter/08-same-adapter-texture-architecture.md)。第 9 节是机制探针，第 10–11 节是集成与候选件，第 12 节记录冻结 DLL 和真实负载。 |
| 跨卡交付 | [09 Staging 实验记录](research/cross-adapter/09-cross-adapter-delivery.md)按实验顺序保留失败调度、目标上传、启动交叉、同源 ICQ、回放和复现方法；[10 工程复审](research/cross-adapter/10-staging-baseline-review.md)解释证据能支持哪些设计判断。 |

报告号用于识别既有引用。后续研究放入相应主题，用问题或实验命名；新的结论可链接原实验的修正依据。文档维护分工见 [AGENTS.md](../AGENTS.md)。
