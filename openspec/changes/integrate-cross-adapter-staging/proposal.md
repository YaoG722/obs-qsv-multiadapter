# 提案 · 跨卡 HEVC SDR 纹理输入

## Why

当 OBS 用 B580 渲染时，维护者需要将 HEVC 编码交给显式选择的 UHD 770，同时可靠地录制和保存回放。独立源端 Staging 已通过动态内容、一次完整图形负载配对和短前端事件重启验证，值得收敛为可持续开发的首个实现。[研究复审](../../../docs/research/10-staging-baseline-review.md)

## What Changes

- 扩展现有 HEVC texture ID，在已验证的跨卡 NV12 布局上支持所选编码设备，同卡继续走原生 GPU 复制。
- 对已有 raw 和 texture 配置保留具体设备选择，明确无保存值时两种入口各自的默认和失败边界。
- 将一次回调延后的帧、key 交接、输出停止及重建纳入隔离验收，建立冷启动到首包的可复核记录。保留研究补丁与冻结产物作为对照。

## Capabilities

### New Capabilities

无。

### Modified Capabilities

- `obs-plugin-integration` 扩展纹理回调的可接受适配器组合、正常及失败交接、回放与共享输出行为。
- `adapter-selection` 区分 raw 与 texture 的初次预选，在属性与创建时一致处理未保存、不可用以及显式选择。

## Impact

改动范围预计为 OBS HEVC 入口、实例持有的源 reader 与 VPL 表面填充边界，以及相应的本地化错误和测试。目标平台仍为 OBS 33.0.3 / D3D11 / VPL 2.x；本提案沿用公共编码及交包契约。首个受验场景是 B580 → UHD 770、2560×1440p60 NV12。其他布局需要各自的支持判定和验证。本提案供维护者审查，实施、实际使用验收与合并为后续步骤。
