# ADR 0004 · 首个跨卡版本的 OBS HEVC 入口

维护者于 2026-12-12 确认采用。首个跨卡版本仅注册 `obs_qsv_ma_hevc_texture`，用户在同一入口选择 GPU。生产实施与验证由 [PR #6](https://github.com/YaoG722/obs-qsv-multiadapter/pull/6) 跟踪。本文修订了初稿中将历史测试配置迁移列为专门验收的建议。

## Raw 解决过什么问题

OBS 33.0.3 的普通帧接口能把受支持的 SDR 输出（例如 BGRA）转换为 NV12，也能服务没有活动 NV12 编码纹理、使用 CPU 输出缩放的配置。GPU 路径要求实际视频 mix 有活动 NV12 纹理；启用编码器缩放时还要支持 GPU 缩放。一个 BGRA 捕获源经过 OBS 合成输出 NV12，与把 OBS 视频输出格式设为 BGRA 是两种配置。仅移除注册会收窄后者的支持面。[OBS 对 GPU 转换的判定](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs.c#L145-L165) · [OBS 连接普通帧或 GPU 输入](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c#L352-L385) · [插件的创建检查](../../src/obs-hevc-encoder.cpp)

在维护者固定的 1440p60 NV12 用途中，空 Raw consumer 已使图形分从 14747 降至 14133，GT1/GT2 渲染失约 46.3%/59.5%。实验没有运行编码器。Raw 后端优化无法单独消除这项上游开销。相反，Staging 通过纹理回调取得源资源，仍可按需处理 CPU 可读平面；一次真实负载筛查在图形窗口中保持连续输出。两次配对的问题和对照组不同，两个百分比不能直接比较。[空消费者对照](../research/raw/07-timespy-replay-pilot.md) · [跨卡筛查与局限](../research/cross-adapter/09-cross-adapter-delivery.md)

## 产品取舍

| 选项 | 能保住什么 | 长期成本与配置影响 |
|---|---|---|
| 继续显示两个 ID | 普通帧配置可直接使用；现有宿主测试可原样运行 | 用户要理解两种输入。同一张 GPU 可以从两个入口进入，默认选卡和缩放行为不同，还需分别维护错误、选择和回放覆盖。 |
| 将 Raw 标记 deprecated，或在纹理入口内部 reroute | 已存 Raw ID 可阶段性沿用，或在丢失 NV12 纹理时继续编码 | 前者仍要维护真实 Raw 行为；后者让一次看似正常的录制重新启用高负载敏感路径。适用于能列出具体依赖用户的过渡期。 |
| 保留已验收的 Texture ID，停止注册 Raw（采用） | 当前 Texture 配置保留 ID 和显式设备键。同一入口按 LUID 决定交付；无需维持兼容实例或在后台改配置 | 有复用价值的隔离 profile 和工具直接更新。无 NV12 GPU mix 或仅 CPU 缩放时，用户需调整输出设置或自行选择其他编码器。 |

复用 Raw ID 作为新纹理入口会改变其输入、默认 GPU 和失败语义，并同时影响已验收 Texture 配置；第三个 ID 会增加入口。本项目尚未正式发布，已知旧配置主要来自隔离实验。维护者确认直接更新有用测试配置，清理废弃项。正常使用时选择 GPU 和编码参数即可。后续若出现确有价值且 GPU 纹理无法覆盖的实际工作流，再依据证据复议普通帧支持。
## 配置和验证的影响

决策前的 Portable 配置调查发现，`P1Test`、`B1Clean` 保存过 Raw 录制 ID；其中 `B1Clean` 同时保存 UHD 的 `adapter_id` 和 ICQ 28。OBS 高级输出分别用 `AdvOut/Encoder`、`AdvOut/RecEncoder` 选择编码器，`RecEncoder=none` 表示复用流编码器；属性分别来自 `streamEncoder.json` 和 `recordEncoder.json`。未知 ID 在 libobs 中仍可能创建占位对象，但没有 create 回调，无法完成初始化。前端能报告缺失 ID；插件的 create 此时没有机会设置 last error。[高级输出创建](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/utility/AdvancedOutput.cpp#L63-L132) · [缺失检查](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/widgets/OBSBasic_Profiles.cpp#L1063-L1132) · [libobs 创建及初始化](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c#L673-L702)

上述前端行为用于解释旧实验配置失效的原因。此次决策不建立自动迁移、兼容入口、额外备份或手动迁移验收。Agent 直接更新仍有价值的测试配置及工具，清理重复副本和废弃产物。研究原件、可复现的冻结 DLL 和历史结论保留在其证据目录；历史源码由 Git 定位。[设置页切换行为](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/settings/OBSBasicSettings.cpp#L4040-L4095)

保留后端 `RawNv12Frame`、独立 Y/UV stride、Map WRITE 和边缘填充，以及使用它们的硬件矩阵、同源 ICQ 和 padding 测试。当前候选用它们处理跨卡目标对齐填充，并以三种尺寸的 Raw/Staging 同目标解码对照验证。宿主和 Portable 工具已将官方并发、共享输出、分频时间戳、属性与重启断言转到唯一入口，保留旧 ID 不再注册的负断言。旧 BGRA 正例保存在历史研究，新入口验证无活动 NV12 纹理时清晰失败。52 轮工具的插件组也已更新为 Texture 和显式设备参数；历史 Raw 52 轮结果仍只证明当时版本，生产基线 `34ed8af` 已完成两轮各 52 次跨卡启停及空纹理对照，维护者于 2026-12-13 接受资源与日常使用结果。[候选验证](../research/cross-adapter/production-candidate.md) · [宿主测试](../../tests/integration/obs_host_test.cpp) · [Portable 工具](../../tests/integration/run_portable_obs_suite.py) · [独立硬件测试](../../tests/hw_matrix_tests.cpp) · [同源探针](../../experiments/cross-adapter/icq-compare.cpp)
