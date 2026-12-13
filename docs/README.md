# 项目文档

## 快速使用

本插件让 OBS 保持当前渲染 GPU，同时指定另一张 Intel GPU 或同卡执行 HEVC 编码。0.1.0 正在审查，尚未发布。建议先在 Windows x64 的 OBS 33.0.3 便携副本试用。关闭 OBS，把构建得到的整个 obs-qsv-multiadapter 文件夹放到便携根目录的 plugins 下，确保 DLL 与 data 同级。

在「设置 → 高级」使用 NV12、8 位 SDR，在「输出 → 高级 → 录像」选择标准录像和 **QuickSync HEVC (多适配器)**，按型号和 PCI 地址选定 Intel 编码 GPU。应用后重开核对，先短录并播放，再试回放。若启动失败，检查 OBS 日志中的 obs-qsv-ma、设备选择和视频格式，先关闭输出缩放排查。卸载前切回官方编码器，退出 OBS 后移走本插件目录即可。

目前只支持 HEVC Main。同卡走 GPU 复制，跨卡有回读上传成本。实际验证以 B580 渲染、B580 或 UHD 770 编码为主。换卡后同一 ICQ 可能产生不同文件大小。详见[参数映射与协商](guides/encoder-settings.md)。

正式规格已包含统一入口和跨卡交付，见 [PR #6 归档](../openspec/changes/archive/2026-12-13-integrate-cross-adapter-staging/tasks.md)。

| 我想了解 | 从这里开始 |
|---|---|
| 选一张 Intel GPU 后，谁交付像素、谁持有 surface、谁交付包？ | [当前编码架构](architecture.md)，再查 [adapter-selection](../openspec/specs/adapter-selection/spec.md)、[OBS 集成](../openspec/specs/obs-plugin-integration/spec.md) 和 [VPL HEVC 契约](../openspec/specs/vpl-hevc-encoding/spec.md)。 |
| 如何构建、配置 Portable、确认实际加载的路径？ | [构建与隔离验证](guides/build-and-test.md) 和[集成工具用法](../tests/integration/README.md)。 |
| 为什么换卡后文件变大，9999 MiB 能保留多久？ | [码率控制、同源画质比较与回放容量](guides/rate-control.md)。 |
| 为什么选择这套实现？ | [独立插件、物理身份和资源寿命](adr/0001-vpl-device-binding.md)；[同卡 Texture 与内部表面](adr/0002-texture-delivery.md)；[跨卡 Staging 的工程化方向](adr/0003-cross-adapter-staging.md)、[统一 HEVC 入口](adr/0004-hevc-entry.md)。 |
| 下一个正式行为如何讨论、实现与验收？ | [活动 Change 与历次归档](../openspec/changes/)。长期技术候选见 [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。 |
| 已验收基线经过哪些验证，还有哪些边界？ | [单入口跨卡候选](research/cross-adapter/production-candidate.md)记录代码边界、启动交叉、布局、完整 Mover、产物身份、52 轮资源对照、Time Spy、日常使用及证据边界。 |
| 工程复审曾建议保留 Raw，今天还适用吗？ | [统一入口决策与历史配置影响](adr/0004-hevc-entry.md)重新审视报告 09、10 当时的兼容建议。历史 Raw 功能、P1 原件和后端平面输入仍可独立查阅。 |

## 按问题查研究原件

| 研究主题 | 原件和阅读顺序 |
|---|---|
| 平台与最初选型 | [01 环境、驱动与工作流](research/foundations/01-environment-and-baseline.md)；[02 固定上游源码审计与方案核实](research/foundations/02-ecosystem-and-code-audit.md)；[03 双卡枚举、表面和生命周期实验](research/foundations/03-experiments-and-findings.md)；[04 当时的候选路线与约束](research/foundations/04-architecture-options-and-roadmap.md)。04 的路线顺序是早期判断。 |
| 普通帧为何在功能验证后退出主线 | [05 P1 后端、宿主、录制与 52 轮对照](research/raw/05-p1-verification-report.md)；[06 构建纠偏、异步后端与低负载复测](research/raw/06-p1.1-architecture-assessment.md)；[07 游戏捕获与空 Raw consumer 的 E/F 实验](research/raw/07-timespy-replay-pilot.md)。三组材料回答功能、工程开销与高负载连续性三个不同问题。 |
| 同卡交付 | [08 原生表面探针、OBS 集成与阶段验收](research/same-adapter/08-same-adapter-texture-architecture.md)。第 9 节是机制探针，第 10–11 节是集成与候选件，第 12 节记录冻结 DLL 和真实负载。 |
| 跨卡交付 | [09 Staging 实验记录](research/cross-adapter/09-cross-adapter-delivery.md)按实验顺序保留失败调度、目标上传、启动交叉、同源 ICQ、回放和复现方法；[10 工程复审](research/cross-adapter/10-staging-baseline-review.md)解释证据能支持哪些设计判断。 |

报告号用于识别既有引用。后续研究放入相应主题，用问题或实验命名；新的结论可链接原实验的修正依据。文档维护分工见 [AGENTS.md](../AGENTS.md)。

报告 04 将 Grill Me 列作重要取舍的可选讨论方式。本机对应的 `grilling` 技能按依赖分轮澄清决策；讨论结束后，由 ADR 记录有长期影响的选择及其状态，由 OpenSpec Change 描述拟改变的契约和验收。历史补录以可查的报告、归档和代码为据。
