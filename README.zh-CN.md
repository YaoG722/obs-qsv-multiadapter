# Intel QSV Multi-Adapter for OBS Studio

[English](README.md) · 简体中文

**在 OBS 中单独指定负责录制和回放编码的 Intel 显卡，保留原来的渲染显卡。**

如果电脑同时配有 Intel Arc 独显和 Intel 核显，两张显卡可能都支持 Quick Sync Video（QSV）硬件编码。OBS 33.0.3 自带的 QuickSync HEVC 编码器没有选卡功能。安装插件后，原来的编码器仍然可用，列表中会多出一项 **QuickSync HEVC（可指定 GPU）**。你可以用 Arc 运行游戏、渲染 OBS 场景，把录制交给核显，停止录制和回放缓存后，也可以选回 Arc。

插件采用独立的 **Intel VPL 2.x** 编码后端。每个编码器实例都绑定到选定的物理显卡，由 VPL 管理编码所需的视频表面。插件会根据渲染和编码是否使用同一张显卡，自动选择传输方式。

- **同卡编码**时，插件与 OBS 同步访问共享纹理，在 GPU 内完成画面复制。
- **跨卡编码**时，插件用一个缓冲区暂存当前帧，等下一帧到达时再读回并上传到编码显卡。

两种方式共用一套 HEVC 设置。把编码交给另一张显卡能分担工作，也增加了传输画面的开销，实际表现取决于硬件和录制内容。

![OBS 录制设置中展开的“编码 GPU”列表，可选择 Intel UHD Graphics 770 或 Arc B580](docs/images/encoding-gpu.zh-CN.jpg)

## 开始使用

v0.1.0 尚未发布。发布后可在 [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases) 下载 Windows x64 压缩包。目前也可以[从源码构建](docs/guides/build-and-test.md)。

[安装插件](docs/guides/recording.zh-CN.md)后，打开 **设置 → 输出**，将 **输出模式** 改为 **高级**。在 **录制** 页将 **类型** 设为 **标准**，在 **视频编码器** 中选择 **QuickSync HEVC（可指定 GPU）**，再从 **编码 GPU** 列表中选择显卡。

[录制与回放缓存](docs/guides/recording.zh-CN.md#录制与回放缓存) · [编码器设置](docs/guides/recording.zh-CN.md#编码器设置) · [常见问题](docs/guides/recording.zh-CN.md#常见问题)

## 兼容性

- 适用于 Windows x64 和 OBS Studio 33 及以上版本。所选 Intel 显卡及驱动需要支持通过 Intel VPL 2.x 进行 HEVC 硬件编码。
- 目前支持 HEVC Main，输入为 NV12 格式的 8 位 SDR 视频。录制 H.264、AV1、10 位视频或 HDR 时，请选用支持相应格式的其他编码器。
- 已在 Windows 11 和 OBS Studio 33.0.3 下验证 2560 × 1440、60 帧/秒的录制与回放。测试中由 Arc B580 渲染，分别使用 B580 和 UHD Graphics 770 编码，保存为带四条 AAC 音轨的混合 MP4 文件。

## 参与开发

[编码架构](docs/architecture.md) · [OBS 设置与 VPL 参数映射](docs/guides/encoder-settings.md) · [研究记录与设计决策](docs/README.md) · [贡献指南](CONTRIBUTING.md)

[GPL-2.0-or-later](LICENSE) · [第三方声明](NOTICE.txt)
