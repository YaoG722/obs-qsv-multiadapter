# Proposal

## Why

P1 已在固定 `main` 基线完成并通过复审，但真实游戏负载、同卡与跨卡的帧时间收益、编码质量成本及热路径 CPU/GPU 分解尚未测量。先系统评估现有状态与边界并建立可复现基准，才能决定是否需要结构调整或优化，避免基于代码观感和合成吞吐提前扩展架构。

## What Changes

- 对 P1 的模块边界、OBS callback 契约、VPL session/surface 生命周期、异步任务和输出队列、参数读取与协商、适配器发现及测试/构建链路形成有源码位置和上游依据的架构评估。
- 记录应保留的设计、低风险简化点、候选结构调整、依赖性能证据的事项及应留到具体 codec/像素格式开发时解决的问题。
- 固定 P1 合并版本作为不可变对照，设计无 OBS、OBS 仅捕获/渲染、官方 B580 QSV、本插件 B580、本插件 UHD 770 的对照方案，覆盖真实游戏帧时间、CPU/GPU、编码延迟、画质/体积、即时回放与资源趋势。
- 复核历史 CMake cache 与 DLL 的优化标志差异，提供独立、干净的 Windows x64 Release preset，作为未修改 P1 源码的优化型软件基线，并用既有测试设施验证。
- 本阶段不修改生产编码器架构，不启用新的 codec、像素格式或 OBS encoder capability，不实施编码热路径性能优化。允许小型构建复现工具及隔离测试工具。真实游戏/3DMark 测试方案先行复审，并由维护者确认环境、具体负载及测试成本。
- 将结论和可复现条件写入 `docs/research/06-p1.1-architecture-assessment.md`，用于决定之后是否提出实现型 OpenSpec change。

## Capabilities

### New Capabilities

无。

### Modified Capabilities

无。P1.1 是研究、验证计划和工程决策记录，不改变编码器外部行为。配置文件 `.openspec.yaml` 设置 `skip_specs: true`。

## Impact

- 主要输入为 P1 基线 `14202ec1b6c473fa84cfc244cf6570c33e1eacb3`、`src/`、测试工具、P1 研究报告及 OBS 33.0.3 / Intel oneVPL 2.17 固定源码。
- 交付限于 `docs/research/`、本 OpenSpec change，以及不改变生产编码器行为的小型构建复现或测试基础设施改善。不更改日常 OBS 或系统配置。
- 硬件测量保持 HAGS 开启，并在 `_sandbox/` 的 Portable OBS 与固定素材/场景中进行。重大结构变更需要独立方案与用户决定。
