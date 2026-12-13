<h1 align="center">Intel QSV Multi-Adapter</h1>

<p align="center"><strong>面向 Intel 多 GPU 系统的 OBS Studio 硬件编码插件</strong></p>

<p align="center">
  <img alt="Windows x64" src="https://img.shields.io/badge/Windows-x64-64748b?style=flat-square">
  <img alt="OBS Studio 33+" src="https://img.shields.io/badge/OBS%20Studio-33%2B-2563eb?style=flat-square">
  <a href="LICENSE"><img alt="GPL-2.0-or-later" src="https://img.shields.io/badge/license-GPL--2.0--or--later-64748b?style=flat-square"></a>
</p>

<p align="center">
  <a href="https://github.com/YaoG722/obs-qsv-multiadapter/releases"><strong>版本下载</strong></a> ·
  <a href="docs/guides/recording.zh-CN.md">使用指南</a> ·
  <a href="README.md">English</a> · 简体中文
</p>

## 项目介绍

让 Intel Arc 独显负责游戏和 OBS 渲染，将录制编码交给 Intel 核显；也可以继续使用 Arc 编码。无需改变 OBS 的渲染设备，就能根据实际负载选择更适合的编码 GPU。

在 NVIDIA 或 AMD 独显搭配 Intel 核显的系统中，使用核显进行 Quick Sync Video（QSV）硬件编码是一种常见的用法。但对于同时使用 Intel 独显和核显的用户，OBS 33.0.3 内置 QSV 编码器并未提供设备选择功能。Intel QSV Multi-Adapter 基于现代 Intel VPL 2.x API 构建独立编码后端，旨在为 Intel 多 GPU 系统提供同样灵活的使用方式。

<p align="center">
  <img src="docs/images/encoding-paths.zh-CN.svg" alt="Intel Arc 负责 OBS 渲染，可选择 Arc 同卡编码或 Intel 核显跨卡编码，两种路径共用 VPL 后端" width="900">
</p>

- **自主选择编码 GPU** — 指定物理 Intel GPU，无需切换 OBS 的渲染设备。
- **现代 Intel VPL 后端** — 独立的硬件编码会话，由 VPL 管理编码表面。
- **同卡与跨卡编码** — 插件根据渲染与编码设备自动选择帧交付路径。
- **原生录制与回放缓存** — 延续熟悉的 QSV 设置，支持 CBR、VBR、CQP 和 ICQ，与 OBS 内置 Quick Sync 编码器共存。

## 开始使用

首个版本 v0.1.0 正在准备发布。正式的 Windows x64 插件包将在 [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases) 提供；开发者也可以[从源码构建](docs/guides/build-and-test.md)。

**安装：** 完全退出 OBS，解压插件 ZIP，将整个 `obs-qsv-multiadapter` 文件夹复制到 `%ProgramData%\obs-studio\plugins`（常规安装），或 OBS 根目录下的 `plugins` 文件夹（便携模式）。

**配置：** 打开 OBS 的 **设置 → 输出 → 高级 → 录制**，将类型设为标准，视频编码器选择 **QuickSync HEVC（可指定 GPU）**，然后选择 **编码 GPU**。在高级视频设置中使用 NV12 和 SDR 色彩空间。

<p align="center">
  <img src="docs/images/encoding-gpu.zh-CN.jpg" alt="OBS 高级录制设置中的 QuickSync HEVC（可指定 GPU）编码器，编码 GPU 下拉列表显示 Intel UHD Graphics 770 和 Intel Arc B580" width="760">
</p>

之后即可正常录制或启用回放缓存。完整的安装、编码设置、故障排查及卸载方法见[使用指南](docs/guides/recording.zh-CN.md)。

## 兼容性

| | 要求与支持范围 |
| --- | --- |
| 平台 | Windows x64 · OBS Studio 33 及以上版本 |
| 硬件 | 支持通过 Intel VPL 2.x 进行 HEVC 硬件编码的 Intel GPU 及驱动 |
| 视频 | HEVC Main · 8 位 SDR · NV12 |
| 用途 | 本地录制与回放缓存 |

开发与验证基线为 Windows 11、OBS Studio 33.0.3，以及 Intel Arc B580 与 UHD Graphics 770 组成的双 GPU 系统。已验证同卡与跨卡的 1440p60 HEVC 录制和多音轨混合 MP4 回放。其他硬件组合及 OBS 版本的实际表现可能不同。

当前版本暂不支持 H.264、AV1、Main10 或 HDR。直播尚未经过验证，也不支持动态调整码率。

## 技术实现

插件将硬件编码会话绑定到用户选定的物理 GPU，由 VPL 管理编码表面。对于同卡编码，延续 OBS 的共享纹理交付思路，通过同步机制在 GPU 内复制画面；对于跨卡编码，目前由插件管理延迟 Staging 读回与目标上传，而不依赖 OBS 普通帧交付路径。

两种路径共用 VPL 2.x 编码后端和参数体系。跨 GPU 传输具有额外开销，将编码交给另一张 GPU 并不保证游戏帧率更高。更高效的跨适配器帧交付及编码实现仍是项目持续探索的方向。

[编码架构](docs/architecture.md) · [编码参数映射](docs/guides/encoder-settings.md) · [技术研究与性能证据](docs/README.md)

## 文档与贡献

| | |
| --- | --- |
| 使用插件 | [录制与回放指南](docs/guides/recording.zh-CN.md) |
| 构建与测试 | [构建与分发指南](docs/guides/build-and-test.md) |
| 开发与研究 | [文档索引](docs/README.md) |
| 反馈与贡献 | [Issues](https://github.com/YaoG722/obs-qsv-multiadapter/issues) · [贡献指南](CONTRIBUTING.md) |

## 许可证

本项目采用 [GPL-2.0-or-later](LICENSE) 许可证。第三方组件及相关许可见 [NOTICE](NOTICE.txt)。

本项目为独立开发的插件，与 Intel 或 OBS Project 无隶属或官方认可关系。
