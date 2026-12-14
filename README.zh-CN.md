<h1 align="center">Intel QSV Multi-Adapter</h1>

<p align="center"><strong>自由选择 Intel 编码 GPU 的 OBS Studio 硬件编码插件</strong></p>

<p align="center">
  <img alt="Windows x64" src="https://img.shields.io/badge/Windows-x64-64748b?style=flat-square">
  <img alt="OBS Studio 33+" src="https://img.shields.io/badge/OBS%20Studio-33%2B-2563eb?style=flat-square">
  <a href="LICENSE"><img alt="GPL-2.0-or-later" src="https://img.shields.io/badge/license-GPL--2.0--or--later-64748b?style=flat-square"></a>
</p>

<p align="center">
  <a href="https://github.com/YaoG722/obs-qsv-multiadapter/releases"><strong>下载</strong></a> ·
  <a href="docs/guides/user-guide.zh-CN.md">使用指南</a> ·
  <a href="README.md">English</a> · 简体中文
</p>

## 项目介绍

让 Intel Arc 独显（dGPU）负责画面渲染，将 OBS 的视频编码任务交给 Intel 核显（iGPU）；也可以继续在 Arc 上完成渲染与编码。

OBS 已经支持在 NVIDIA 或 AMD 独显搭配 Intel 核显的系统中使用 Quick Sync Video（QSV）硬件编码。但在 Intel 独显与核显共存的系统中，OBS 33.0.3 内置 QSV 编码器并未提供明确的编码设备选择功能。**Intel QSV Multi-Adapter** 是独立开发的 OBS Studio 第三方插件，基于 Intel VPL 2.x API 提供可指定 Intel GPU 的硬件编码后端，支持 HEVC（H.265）编码。

<p align="center">
  <img src="docs/images/encoding-paths.zh-CN.svg" alt="可选择 Intel Arc 同卡编码或 Intel 核显跨卡编码，两种路径共用 VPL 后端" width="900">
</p>

在熟悉的 OBS 输出设置中直接指定编码 GPU，使用常见的 QSV 编码参数，并随时切换回 OBS 内置编码器。

## 开始使用

1. 在 [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases) 下载 Windows x64 插件包。
2. 完全退出 OBS，解压 ZIP，将整个 `obs-qsv-multiadapter` 文件夹复制到对应的插件目录：

   | OBS 安装方式 | 插件目录 |
   | --- | --- |
   | 常规安装 | `%ProgramData%\obs-studio\plugins` |
   | 便携模式 | OBS 根目录下的 `plugins` |

3. 在 OBS 的 **设置 → 高级 → 视频** 中使用 NV12 和 SDR 色彩空间。打开 **设置 → 输出**，将输出模式设为 **高级**，视频编码器选择 **QuickSync HEVC（可指定 GPU）**，然后在编码器设置中选择所需的 **编码 GPU**。

<p align="center">
  <img src="docs/images/encoding-gpu.zh-CN.png" alt="OBS 中的 QuickSync HEVC（可指定 GPU）编码器，编码 GPU 列表包含 Intel UHD Graphics 770 和 Intel Arc B580" width="820">
</p>

有关视频格式要求、编码参数、直播与录制配置以及常见问题，请参阅[使用指南](docs/guides/user-guide.zh-CN.md)。

## 兼容性

| | 系统要求 |
| --- | --- |
| 操作系统 | Windows x64 |
| OBS Studio | 33 及以上版本 |
| 编码设备 | 支持通过 Intel VPL 2.x 进行 HEVC 硬件编码的 Intel GPU 及兼容驱动 |
| 视频格式 | HEVC Main · 8 位 SDR · NV12 |

已在 Windows 11、OBS Studio 33.0.3、Intel Arc B580 与 UHD Graphics 770 环境中验证同卡和跨卡编码，包括录制、回放缓存及 SRT 直播输出。

请选择支持 HEVC 的录像格式或直播服务。编码器支持 CBR、VBR、CQP 和 ICQ，暂不支持运行期间动态调整码率。

## 技术实现

插件使用独立的硬件编码会话，并由 VPL 管理内部编码表面。同卡编码延续 OBS 的共享纹理交付思路，在 GPU 内将画面复制到编码表面；跨卡编码目前通过插件自身管理的 Staging 机制完成帧读回与上传。

两种路径共用统一的 VPL 编码后端。通过选择编码 GPU，可以根据实际负载分配渲染与编码任务，但跨 GPU 的帧传输也存在额外开销。提高数据交付及编码效率是项目持续研究的方向。

更多技术细节见[架构文档](docs/architecture.md)。

## 性能表现

Time Spy，Core i5-14600K、Arc B580 渲染，OBS 33.0.3，1440p60 HEVC ICQ 28 回放缓存，HAGS 开启。使用 v0.1.0 正式构建，每种编码方案测试两次，无 OBS 基准测试一次。

| 编码方案 | 平均图形分 | 相对无 OBS | 相对内置 QSV |
| --- | ---: | ---: | ---: |
| 无 OBS | 14957 | — | — |
| 内置 QSV · B580 | 14575 | −2.55% | — |
| 插件 · B580 | 14566 | −2.61% | −0.06% |
| 插件 · UHD 770 | 13973.5 | −6.58% | −4.13% |

六轮 OBS 测试的正式图形测试阶段均无渲染失约和编码跳帧。同卡性能接近内置 QSV，跨卡交付及 UHD 770 编码存在额外的端到端成本。各轮成绩、捕获范围、编码配置、输出验证、码率及硬件观测详见 [v0.1.0 性能基线](docs/research/benchmark-v0.1.0.zh-CN.md)。

## 文档与开发

- [使用指南](docs/guides/user-guide.zh-CN.md) — 安装、配置与故障排查
- [编码架构](docs/architecture.md) — 设备绑定、帧交付与编码后端
- [从源码构建](docs/guides/build-and-test.md) — 开发与分发
- [文档索引](docs/README.md) — 技术参考与研究资料
- [贡献指南](CONTRIBUTING.md) · [Issues](https://github.com/YaoG722/obs-qsv-multiadapter/issues)

## 许可证

本项目采用 [GPL-2.0-or-later](LICENSE) 许可证。第三方组件及相关许可见 [NOTICE](NOTICE.txt)。
