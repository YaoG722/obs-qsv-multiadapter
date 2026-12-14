# ADR 0004 · 首个跨卡版本的 OBS HEVC 入口

维护者于 2026-12-12 确认采用。首个跨卡版本仅注册 `obs_qsv_ma_hevc_texture`，用户在同一入口选择 GPU。生产实施与验证记录见 [PR #6](https://github.com/YaoG722/obs-qsv-multiadapter/pull/6)。

## Raw 解决过什么问题

OBS 33.0.3 的普通帧接口能把受支持的 SDR 输出（例如 BGRA）转换为 NV12，也能服务没有活动 NV12 编码纹理、使用 CPU 输出缩放的配置。GPU 路径要求实际视频 mix 有活动 NV12 纹理；启用编码器缩放时还要支持 GPU 缩放。一个 BGRA 捕获源经过 OBS 合成输出 NV12，与把 OBS 视频输出格式设为 BGRA 是两种配置。仅移除注册会收窄后者的支持面。[OBS 对 GPU 转换的判定](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs.c#L145-L165) · [OBS 连接普通帧或 GPU 输入](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c#L352-L385) · [插件的创建检查](../../src/obs-hevc-encoder.cpp)

[空普通帧回调实验](../research/texture-input.md)在没有编码器时也复现了高负载下的渲染失约。仅优化编码后端无法消除这项上游开销。[跨卡 Staging](../research/cross-adapter.md)在纹理回调中取得源资源，可以自行安排读取时机。

## 产品取舍

| 选项 | 能保住什么 | 长期成本与配置影响 |
|---|---|---|
| 继续显示两个 ID | 普通帧配置可直接使用；现有宿主测试可原样运行 | 用户要理解两种输入。同一张 GPU 可以从两个入口进入，默认选卡和缩放行为不同，还需分别维护错误、选择和回放覆盖。 |
| 将 Raw 标记 deprecated，或在纹理入口内部 reroute | 已存 Raw ID 可阶段性沿用，或在丢失 NV12 纹理时继续编码 | 前者仍要维护真实 Raw 行为；后者让一次看似正常的录制重新启用高负载敏感路径。适用于能列出具体依赖用户的过渡期。 |
| 保留已验收的 Texture ID，停止注册 Raw（采用） | 当前 Texture 配置保留 ID 和显式设备键。同一入口按 LUID 决定交付；无需维持兼容实例或在后台改配置 | 有复用价值的隔离 profile 和工具直接更新。无 NV12 GPU mix 或仅 CPU 缩放时，用户需调整输出设置或自行选择其他编码器。 |

复用 Raw ID 作为新纹理入口会改变其输入、默认 GPU 和失败语义，并同时影响已验收 Texture 配置；第三个 ID 会增加入口。旧入口只用于发布前的原型。正常使用时选择 GPU 和编码参数即可。后续若出现确有价值且 GPU 纹理无法覆盖的实际工作流，再依据证据复议普通帧支持。

## 对配置和验证的影响

[OBS 高级输出](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/utility/AdvancedOutput.cpp#L63-L132)按 ID 创建编码器。缺失 ID 时无法调用插件的 create 回调，前端可以[报告缺失编码器](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/widgets/OBSBasic_Profiles.cpp#L1063-L1132)。保留现有纹理 ID，实验配置直接选择它。

后端继续支持独立 Y/UV 步长、写映射和边缘填充，用于目标对齐、硬件矩阵和同源输入对照。[宿主测试](../../tests/integration/obs_host_test.cpp)检查统一入口的共存、缩放与分频，并确认旧 ID 已停止注册。
