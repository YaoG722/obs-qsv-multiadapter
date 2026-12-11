# ADR 0002 · 同卡使用 OBS 纹理和 VPL 内部表面

**状态：同卡已实施并阶段验收。** P1 通过普通帧和内部显存表面先验证了设备选择、编码和回放。早期规划曾交由官方 QSV 承担同卡纹理编码。空 Raw consumer 的负载对照使项目重新选择产品数据路径。[P1 验证](../research/raw/05-p1-verification-report.md) · [E/F 实验](../research/raw/07-timespy-replay-pilot.md) · [归档的同卡设计](../../openspec/changes/archive/2026-12-11-same-adapter-texture-input/design.md)

当 OBS 和编码器属于同一适配器且有活动 NV12 纹理时，由 keyed mutex 界定源纹理的使用期。复制到 VPL 自己分配的表面，允许 OBS 轮换源纹理，同时复用现有异步后端。GetNativeHandle 返回借用对象，其使用期受当前 surface 引用约束。内部表面避免引入外部分配器；与系统内存输入的合成试验只为所测硬件提供依据。[表面探针与所有权](../research/same-adapter/08-same-adapter-texture-architecture.md) · [分配方式对照](../research/foundations/03-experiments-and-findings.md)

曾考虑外部分配/自有表面池及 VPL import。它们需要另证资源驻留、实际共享模式、异步消费期间的保留与归还。冻结同卡构建在 B580 配对中满足当时的连续性和图形性能目标。若 surface 获取或逐帧打开共享资源成为可重复瓶颈，可在同一目标上重新比较，以动态解码和生命周期检查约束优化。[同卡冻结件与验收范围](../research/same-adapter/08-same-adapter-texture-architecture.md)
