# ADR 0001 · 独立 VPL 插件、物理设备身份与会话寿命

**状态：已实施。** 根据 P1 归档与代码补录。[P1 设计与备选方案](../../openspec/changes/archive/2026-12-11-p1-hevc-multiadapter-encoder/design.md)

维护者要让 B580 保持渲染，并能指定 UHD 770 编码，同时保留官方 QSV。上游源码审计和本机 IDD 虚拟显示副本说明，显示名称或枚举序号均不能稳定标识编码设备。早期评估比较了提取官方 QSV、第三方插件、FFmpeg 和独立 VPL 后端。采用独立模块与 VPL 2.x，可直接按实现绑定 D3D11，并独立验证参数、码流和清理；相应的维护成本是自行满足 OBS 的包、时间戳和停止契约。[上游审计](../research/foundations/02-ecosystem-and-code-audit.md) · [早期选项](../research/foundations/04-architecture-options-and-roadmap.md)

以运行时 LUID 关联 VPL 与 DXGI；配置保存硬件型号与 PCI BDF。PCI 迁移后的唯一同型号重匹配需要警告，多个候选或显式设备不可用时启动失败。匹配设备后校验 D3D11 LUID、SetHandle 和会话平台。属性预选和持久身份有不同寿命。[设备选择规格](../../openspec/specs/adapter-selection/spec.md)

由模块共享一个固定过滤的 loader，枚举与建 session 串行保护；每实例独占目标 device、context 和 session。测试中反复加载 dispatcher/runtime 的组合与持续句柄增长相关，复用 D3D11 设备的组合也曾出现内存增长；当前组合在双卡并发与等时静置复测中表现稳定。过滤配置累积和实例关闭次序同样约束设计。新 runtime 或新增设备刷新需求若改变这些条件，应重做有对照的生命周期测试。[探针条件与组合](../research/foundations/03-experiments-and-findings.md) · [真实后端与宿主对照](../research/raw/05-p1-verification-report.md)
