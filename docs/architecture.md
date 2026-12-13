# 一帧 HEVC 视频怎样经过插件

本文描述 PR #6 已验收、待合并的生产基线 `34ed8af`。main 的已验收同卡实现及历史 Raw 入口仍可由报告 05–08 和归档规格查阅。OBS 负责捕获、合成、色彩转换、输出与回放。插件负责选择物理编码 GPU、把输入交给它、向 OBS 返回 HEVC 包。候选使用唯一入口 `obs_qsv_ma_hevc_texture`，按实例的实际源、目标 LUID 决定交付。[入口决策](adr/0004-hevc-entry.md) · [候选验证](research/cross-adapter/production-candidate.md)

| 输入与可用范围 | 谁持有像素，何时可复用 |
|---|---|
| 同卡 | OBS 在 GPU 编码线程传入源 handle、当次 key 与 PTS。实例在同一物理适配器上打开共享资源，在 key 保护下向 VPL 内部原生表面发出 GPU copy，然后归还 key。此后 OBS 可复用源纹理，编码器异步读取自己的表面。 |
| 跨卡 | 源适配器上的独立 D3D11 device/context 在 key 内复制到一个自有 staging slot。下次回调先消费旧 slot，再交接当前源。目标 surface 先申请，随后 Map 源、填充目标并 Unmap，再异步提交。目标存储尺寸匹配时 UpdateSubresource，需对齐时复用逐平面写映射和边缘填充。 |
| 后端独立 NV12 输入 | 探针、质量对照和硬件测试直接给出 Y、UV 指针及独立 stride。跨卡布局回退也复用这项填充能力。公共异步后端继续负责提交、同步与交包。[原始实验](research/cross-adapter/09-cross-adapter-delivery.md) |

`staging-reader` 持有跨卡源资源与待提交 PTS。每次打开并验证当次源资源，成功 ReleaseSync 后才发布新 key。消费旧帧后当前源交接失败时，回调失败并抑制本次 packet，reader 保持失败状态，避免再次提交旧输入。源端 Map 使用阻塞 READ，驱动调用和停止响应尚无严格上界。跨卡创建阶段对目标普通临时 NV12 纹理执行一次上传并等待 event，释放临时资源后才接收 OBS 帧。相同 DLL 的 on/off 交叉支持其降低首次真实填充长尾；具体运行时机制仍未归因。它没有 VPL 假帧和常驻资源。同卡实例只持有目标后端资源。[reader](../src/staging-reader.cpp) · [表面填充和异步后端](../src/vpl-encoder.cpp)

**选卡与建会话。** 模块加载 VPL dispatcher 并枚举支持 HEVC 的 Intel 硬件。VPL 的扩展设备 LUID 与 DXGI 对应；配置保存型号、子系统和 PCI 地址。会话建立时先解析保存的身份，再验证创建的 D3D11 设备和所选 VPL 实现。设备缺失或有歧义时，调用者收到错误。目标端设备、context 和 session 归每个 encoder 实例所有。[模块入口](../src/plugin-main.cpp) · [枚举与解析](../src/vpl-runtime.cpp) · [选择和绑定依据](adr/0001-vpl-device-binding.md)

**表面与包。** 后端按 Query、Init 和 GetVideoParam 协商参数并核对有效值。填好的内部表面进入 EncodeFrameAsync。硬件可能接收输入而暂不产包，也可能先完成旧任务。后端按 FIFO 同步、复制有效码流区间、回收 bitstream slot；OBS 回调一次至多交一个包。B 帧会重排，PTS 要跟随实际提交的画面。OBS 停止后 destroy 只剩资源回收，独立测试的 EOS drain 才有通道取完尾包。[后端](../src/vpl-encoder.cpp) · [OBS 属性、输入和交包](../src/obs-hevc-encoder.cpp) · [参数与停止契约](../openspec/specs/vpl-hevc-encoding/spec.md)

**读性能记录。** 渲染失约、输出跳帧、编码器回调耗时和解码内容分别反映链路的不同环节。其他消费者也可能触发 OBS 回读。先核对实际源/目标、回调、产物哈希和测试窗口，再比较；换 GPU 时还要记录有效码控、质量和体积。[同卡验收](research/same-adapter/08-same-adapter-texture-architecture.md) · [码率和画质比较](guides/rate-control.md)
