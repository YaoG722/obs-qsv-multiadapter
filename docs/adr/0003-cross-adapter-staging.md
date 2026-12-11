# ADR 0003 · 将已测 Staging 作为首个跨卡生产版本的基础

**状态：工程化方向已确定；生产集成待审。** 当前可复现的路径在实验构建中。实现与实际使用验收分别由生产 Change 和实验记录承载。[工程复审](../research/cross-adapter/10-staging-baseline-review.md) · [研究方向与维护者记录](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)

UHD 直接打开 B580 的 OBS 风格 D3D11 handle 在双卡探针中失败。同一源适配器上的 reader 可以打开该资源，复制到 staging 后再交目标 GPU。固定单槽、延后一帧、目标原生表面上传，在 B580 → UHD 的单次完整负载配对中产出了可解码的回放，两段图形窗口均无 render/output skip。相对官方 B580 图形分下降 4.10%；测试同时改变了编码硬件、传输和实际 ICQ 工作点。[调度对照、有效参数与成绩包](../research/cross-adapter/09-cross-adapter-delivery.md)

维护者认为录像连续性与可接受的实际代价已足以继续完善这条路径。优先把它收敛为可维护的实现；D3D12 共享 buffer/纹理、跨卡 fence、两端 API 衔接及 VPL import 可以独立研究。首帧上传的长尾、停止尾部、布局边界与真实回放流程影响生产取舍。若另一条路径在同目标、同输入和有效参数下能改善这些代价，保留冻结样本用于复核。[研究证据与未验证范围](../research/cross-adapter/10-staging-baseline-review.md)
