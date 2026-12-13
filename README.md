<h1 align="center">Intel QSV Multi-Adapter</h1>

<p align="center"><strong>Flexible Intel GPU encoding for OBS Studio</strong></p>

<p align="center">
  <img alt="Windows x64" src="https://img.shields.io/badge/Windows-x64-64748b?style=flat-square">
  <img alt="OBS Studio 33+" src="https://img.shields.io/badge/OBS%20Studio-33%2B-2563eb?style=flat-square">
  <a href="LICENSE"><img alt="GPL-2.0-or-later" src="https://img.shields.io/badge/license-GPL--2.0--or--later-64748b?style=flat-square"></a>
</p>

<p align="center">
  <a href="https://github.com/YaoG722/obs-qsv-multiadapter/releases"><strong>Releases</strong></a> ·
  <a href="docs/guides/recording.md">User guide</a> ·
  English · <a href="README.zh-CN.md">简体中文</a>
</p>

## Overview

Run your game and OBS on an Intel Arc graphics card, and use Intel integrated graphics to encode your recordings — or keep encoding on Arc. Choose the GPU that suits your workload, without changing the GPU that renders OBS.

OBS already supports using Intel Quick Sync Video (QSV) alongside NVIDIA and AMD graphics. On a system with both an Intel discrete GPU and an Intel iGPU, however, the built-in QSV encoder in OBS 33.0.3 does not offer a device selector. Intel QSV Multi-Adapter brings that flexibility to Intel multi-GPU systems through an independent encoder built on the modern Intel VPL 2.x API.

<p align="center">
  <img src="docs/images/encoding-paths.en-US.svg" alt="Intel Arc renders OBS; choose either Arc for same-adapter HEVC encoding or the Intel iGPU for cross-adapter HEVC encoding, using one shared VPL backend" width="900">
</p>

- **Explicit GPU selection** — choose a physical Intel GPU without moving OBS to another adapter.
- **Modern Intel VPL backend** — independent hardware sessions and VPL-managed encoding surfaces.
- **Same-adapter and cross-adapter delivery** — the plugin selects the delivery path automatically.
- **Native OBS recording and Replay Buffer** — familiar QSV controls, including CBR, VBR, CQP and ICQ. The built-in Quick Sync encoder remains available.

## Getting started

The first release, v0.1.0, is in preparation. Published Windows x64 packages will appear on [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases); developers can already [build from source](docs/guides/build-and-test.md).

**Install:** Close OBS and extract the plugin ZIP. Copy the entire `obs-qsv-multiadapter` folder to `%ProgramData%\obs-studio\plugins` (standard installation), or the `plugins` folder at the OBS root (Portable mode).

**Configure:** In OBS, go to **Settings → Output → Advanced → Recording**. Set Type to Standard, choose **QuickSync HEVC (GPU Selection)** as the video encoder, and select an **Encoding GPU**. Use NV12 and an SDR color space in the Advanced video settings.

<p align="center">
  <img src="docs/images/encoding-gpu.en-US.jpg" alt="OBS Advanced recording settings with QuickSync HEVC (GPU Selection) and the Encoding GPU menu showing Intel UHD Graphics 770 and Intel Arc B580" width="760">
</p>

Start recording as usual, or enable Replay Buffer. See the [recording guide](docs/guides/recording.md) for installation details, encoder settings, troubleshooting and uninstalling.

## Compatibility

| | Requirements and support |
| --- | --- |
| Platform | Windows x64 · OBS Studio 33 or later |
| Hardware | Intel GPU and driver with a VPL 2.x hardware HEVC implementation |
| Video | HEVC Main · 8-bit SDR · NV12 |
| Output | Local recording and Replay Buffer |

The development and verification baseline is OBS Studio 33.0.3 on Windows 11 with an Intel Arc B580 and UHD Graphics 770, tested with both same-adapter and cross-adapter 1440p60 HEVC recording and multitrack Hybrid MP4 replays. Other device combinations and OBS versions may behave differently.

H.264, AV1, Main10 and HDR are not available in this version. Streaming has not been validated; live bitrate changes are not supported.

## Under the hood

The encoder binds a hardware session to the selected physical adapter and uses VPL-managed encoding surfaces. When the render and encoding GPUs are the same, the plugin follows OBS's shared-texture approach, synchronizing access and copying the frame on the GPU. Across adapters, it currently uses a delayed staging readback and upload, managed within the plugin rather than OBS's ordinary frame delivery path.

Both paths share the same VPL 2.x encoding backend and parameter model. Transferring frames between GPUs adds overhead, so offloading encoding does not guarantee higher game frame rates. Improving cross-adapter delivery and the encoding implementation remains an ongoing area of research.

[Architecture](docs/architecture.md) · [Encoder parameter mapping](docs/guides/encoder-settings.md) · [Research and performance evidence](docs/README.md)

## Documentation & contributing

| | |
| --- | --- |
| Using the plugin | [Recording and Replay Buffer guide](docs/guides/recording.md) |
| Building and testing | [Build and distribution guide](docs/guides/build-and-test.md) |
| Development and research | [Documentation index](docs/README.md) |
| Feedback | [Issues](https://github.com/YaoG722/obs-qsv-multiadapter/issues) · [Contributing](CONTRIBUTING.md) |

## License

[GPL-2.0-or-later](LICENSE). See [NOTICE](NOTICE.txt) for third-party attribution and licenses.

An independent project; not affiliated with or endorsed by Intel or the OBS Project.
