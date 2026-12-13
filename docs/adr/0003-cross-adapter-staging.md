# ADR 0003 · 将已测 Staging 作为首个跨卡生产版本的基础

**状态已接受，生产基线 `34ed8af` 于 2026-12-13 通过维护者验收。** 维护者确认以已测 Staging 为首个正式跨卡实现的基础，统一入口见 ADR 0004。实现、工程验证和实际使用验收由生产 Change 跟踪。冻结研究件与候选件各自保留产物身份。[工程复审](../research/cross-adapter/10-staging-baseline-review.md) · [统一入口](0004-hevc-entry.md) · [候选验证](../research/cross-adapter/production-candidate.md)

UHD 直接打开 B580 的 OBS 风格 D3D11 handle 在双卡探针中失败。同一源适配器上的 reader 可以打开该资源，复制到 staging 后再交目标 GPU。冻结研究件 `82b4d12` 使用固定单槽、延后一帧、目标原生表面上传，在 B580 → UHD 的单次完整负载配对中产出了可解码的回放，两段图形窗口均无 render/output skip。相对官方 B580 图形分下降 4.10%；测试同时改变了编码硬件、传输和实际 ICQ 工作点。[调度对照、有效参数与成绩包](../research/cross-adapter/09-cross-adapter-delivery.md)

维护者认为录像连续性与可接受的实际代价已足以继续完善这条路径。生产基线保留单槽方案。D3D12 共享 buffer/纹理、跨卡 fence、两端 API 衔接及 VPL import 可以独立研究。首帧上传的长尾、停止尾部、布局边界与真实回放流程影响生产取舍。若另一条路径在同目标、同输入和有效参数下能改善这些代价，保留冻结样本用于复核。[研究证据与未验证范围](../research/cross-adapter/10-staging-baseline-review.md)
