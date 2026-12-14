# 提案 · 跨卡 HEVC SDR 纹理输入

## Why

当 OBS 用 B580 渲染时，维护者需要将 HEVC 编码交给显式选择的 UHD 770，同时可靠地录制和保存回放。独立源端 Staging 已通过动态内容、一次完整图形负载配对和短前端事件重启验证，值得收敛为可持续开发的首个实现。[研究复审](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/cross-adapter/10-staging-baseline-review.md)

## What Changes

- 扩展现有 HEVC texture ID，在已验证的跨卡 NV12 布局上支持所选编码设备，同卡继续走原生 GPU 复制。
- **BREAKING · 维护者已确认**：只注册 `obs_qsv_ma_hevc_texture`；现有 texture 配置继续解析显式设备键，直接更新有用的旧隔离配置和工具，清理废弃配置。保留后端独立 NV12 平面输入与历史实验。[入口取舍与配置证据](../../../../docs/adr/0004-hevc-entry.md)
- 将一次回调延后的帧、key 交接、输出停止及重建纳入隔离验收，建立冷启动到首包的可复核记录。保留研究补丁与冻结产物作为对照。

## Capabilities

### New Capabilities

无。

### Modified Capabilities

- `obs-plugin-integration` 更新公开 ID、官方并发和输入格式边界，覆盖同卡及跨卡的交接、回放与共享输出。
- `adapter-selection` 统一 HEVC 入口的初次预选，在属性与创建时一致处理未保存、不可用以及显式选择。
- `vpl-hevc-encoding` 明确接收输入、延后提交与已受理未交付尾包的区别。

## Impact

改动范围预计为 OBS HEVC 入口、实例持有的源 reader 与 VPL 表面填充边界，以及相应的本地化错误和测试。目标平台仍为 OBS 33.0.3 / D3D11 / VPL 2.x；本提案沿用公共编码及交包契约。首个受验场景是 B580 → UHD 770、2560×1440p60 NV12。其他布局需要各自的支持判定和验证。主要设计与统一入口已获维护者确认，现进入工作分支实施；工程验证、实际使用验收与合并分别跟踪。
