# 一帧 HEVC 视频怎样经过插件

本文描述 main 的两条输入路径，并标出实验构建从哪里接入。OBS 负责捕获、合成、色彩转换、输出与回放。插件负责选择物理编码 GPU、把输入交给它、向 OBS 返回 HEVC 包。

| 输入与可用范围 | 谁持有像素，何时可复用 |
|---|---|
| main · `obs_qsv_ma_hevc` | libobs 通过普通帧回调给出 NV12 的 Y、UV 指针和各自的 stride。后端写映射一张 VPL 内部表面，逐平面复制并填充对齐边缘，Unmap 后异步提交。上游为普通帧消费者启用的回读可能已在 OBS 图形线程等待。 |
| main · `obs_qsv_ma_hevc_texture` | OBS 在 GPU 编码线程传入源 handle、当次 key 与 PTS。实例在同一物理适配器上打开共享资源，在 key 保护下向 VPL 内部原生表面发出 GPU copy，然后归还 key。此后 OBS 可复用源纹理，编码器异步读取自己的表面。 |
| 实验 · B580 → UHD 770 | 源适配器上的独立 D3D11 设备在 key 内复制到自己的 staging。单槽延后一帧，下次回调先读取上一帧并向目标原生表面上传，再交接当前帧。读回发生在插件的纹理回调，首帧可以无包，最后停止时槽内可能还有一个原始输入。冻结 DLL 来自实验补丁构建；普通顶层构建提供上面两条生产路径。[实验构建、数据及限制](research/cross-adapter/09-cross-adapter-delivery.md) |

**选卡与建会话。** 模块加载 VPL dispatcher 并枚举支持 HEVC 的 Intel 硬件。VPL 的扩展设备 LUID 与 DXGI 对应；配置保存型号、子系统和 PCI 地址。会话建立时先解析保存的身份，再验证创建的 D3D11 设备和所选 VPL 实现。设备缺失或有歧义时，调用者收到错误。目标端设备、context 和 session 归每个 encoder 实例所有。[模块入口](../src/plugin-main.cpp) · [枚举与解析](../src/vpl-runtime.cpp) · [选择和绑定依据](adr/0001-vpl-device-binding.md)

**表面与包。** 后端按 Query、Init 和 GetVideoParam 协商参数并核对有效值。填好的内部表面进入 EncodeFrameAsync。硬件可能接收输入而暂不产包，也可能先完成旧任务。后端按 FIFO 同步、复制有效码流区间、回收 bitstream slot；OBS 回调一次至多交一个包。B 帧会重排，PTS 要跟随实际提交的画面。OBS 停止后 destroy 只剩资源回收，独立测试的 EOS drain 才有通道取完尾包。[后端](../src/vpl-encoder.cpp) · [OBS 属性、输入和交包](../src/obs-hevc-encoder.cpp) · [参数与停止契约](../openspec/specs/vpl-hevc-encoding/spec.md)

**读性能记录。** 渲染失约、输出跳帧、编码器回调耗时和解码内容分别反映链路的不同环节。其他消费者也可能触发 OBS 回读。先核对实际源/目标、回调、产物哈希和测试窗口，再比较；换 GPU 时还要记录有效码控、质量和体积。[同卡验收](research/same-adapter/08-same-adapter-texture-architecture.md) · [码率和画质比较](guides/rate-control.md)
