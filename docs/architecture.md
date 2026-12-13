# 一帧 HEVC 视频怎样经过插件

OBS 负责捕获、合成、色彩转换和输出。插件从 OBS 接收一张可复用的 NV12 纹理，向 OBS 返回 HEVC 视频包。直播、录制、回放共用这个接口。数据走哪条路径取决于渲染和编码所在的物理适配器。

## 选中一块卡，建立一个会话

[模块](../src/plugin-main.cpp)加载 Intel VPL dispatcher。[设备枚举](../src/vpl-runtime.cpp)把 VPL 硬件实现与 DXGI 适配器对应起来。配置保存硬件型号、子系统和 PCI 地址。创建编码器时，插件解析选择，建立目标 D3D11 设备，用它初始化 VPL 会话并核对实际绑定。每个编码器实例独占自己的目标设备、上下文和会话。

比较当前渲染设备与目标设备的本地唯一标识符（LUID），即可确定能否在同一适配器内复制。在同一块物理显卡上创建的两个 D3D11 设备仍有不同的资源所有权。使用原生纹理时还要检查所属设备，必要时通过 [IUnknown 核对 COM 身份](https://github.com/MicrosoftDocs/win32/blob/215331f9a813328460cc1f0573581da2df1b7a68/desktop-src/com/rules-for-implementing-queryinterface.md)。[设备选择依据](research/device-binding.md)

## 在 OBS 复用纹理前交接画面

[OBS 入口](../src/obs-hevc-encoder.cpp)只注册 `obs_qsv_ma_hevc_texture`。每次回调带有共享句柄、互斥锁的键值和显示时间戳（PTS）。OBS 授予的是一次读取机会。插件取得锁后发出复制命令，成功释放锁后才返回新的键值。

- **同卡**时，直接在 GPU 上复制到 VPL 管理的内部编码表面。原生纹理句柄从表面借用，使用期间必须保留表面引用。[共享纹理与同步实验](research/texture-input.md)
- **跨卡**时，[源端读取器](../src/staging-reader.cpp)在渲染适配器上使用独立设备和上下文，先把画面复制到自有的 staging 资源，保存对应的 PTS。下一次回调先处理这份副本，再接收新画面。第一次回调只存入画面。[单槽调度与首次上传实验](research/cross-adapter.md)

处理跨卡副本时，插件先取得目标表面，再映射源端资源。存储尺寸匹配时直接调用 UpdateSubresource，需要补齐边缘时则按 Y 和 UV 各自的步长写入。解除映射后才异步提交编码。驱动的阻塞读取可能延长回调和停止时间。如果上一帧已提交，但当前源交接失败，插件抑制本次交包并终止该实例的后续处理，避免重复提交上一帧。

## 从编码表面到视频包

[公共后端](../src/vpl-encoder.cpp)用 Query、Init 和 GetVideoParam 协商并核对[编码参数](guides/encoder-settings.md)。EncodeFrameAsync 可以接收一帧而暂不产包。后端按提交顺序同步任务，把有效码流复制到独立存储，再复用输出缓冲区。每次 OBS 回调最多交付一个包。含 B 帧时解码顺序与显示顺序可能不同，返回包的 PTS 必须跟随对应画面。

输出层决定如何封装、发送或缓存这些包。最后一个输出停止后，OBS 销毁回调负责清理资源。独立编码测试可以继续取完尾包，两者的计数方式见[输出生命周期](research/output-lifecycle.md)和[编码规格](../openspec/specs/vpl-hevc-encoding/spec.md)。
