<h1 align="center">Intel QSV Multi-Adapter</h1>

<p align="center"><strong>Flexible Intel GPU encoding for OBS Studio</strong></p>

<p align="center">
  <img alt="Windows x64" src="https://img.shields.io/badge/Windows-x64-64748b?style=flat-square">
  <img alt="OBS Studio 33+" src="https://img.shields.io/badge/OBS%20Studio-33%2B-2563eb?style=flat-square">
  <a href="LICENSE"><img alt="GPL-2.0-or-later" src="https://img.shields.io/badge/license-GPL--2.0--or--later-64748b?style=flat-square"></a>
</p>

<p align="center">
  <a href="https://github.com/YaoG722/obs-qsv-multiadapter/releases"><strong>Download</strong></a> ·
  <a href="docs/guides/user-guide.md">User guide</a> ·
  English · <a href="README.zh-CN.md">简体中文</a>
</p>

## Overview

Let your Intel Arc discrete GPU (dGPU) handle rendering while Intel integrated graphics (iGPU) encode video in OBS — or keep both tasks on Arc.

OBS already supports using Intel Quick Sync Video (QSV) alongside NVIDIA and AMD graphics. However, the built-in QSV encoder in OBS 33.0.3 does not offer an explicit GPU selector for Intel multi-GPU systems. **Intel QSV Multi-Adapter** is a third-party OBS Studio plugin that brings explicit Intel GPU selection to hardware encoding through an independent Intel VPL 2.x backend. It supports HEVC (H.265) encoding.

<p align="center">
  <img src="docs/images/encoding-paths.en-US.svg" alt="Choose Intel Arc for same-adapter encoding or an Intel integrated GPU for cross-adapter encoding, with one shared VPL backend" width="900">
</p>

Choose the encoding GPU directly in OBS, use familiar QSV settings, and switch between the plugin and the built-in encoder whenever you need.

## Getting started

1. Download the Windows x64 plugin ZIP from [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases).
2. Close OBS and extract the ZIP. Copy the entire `obs-qsv-multiadapter` folder to the appropriate plugin directory:

   | OBS installation | Plugin directory |
   | --- | --- |
   | Standard | `%ProgramData%\obs-studio\plugins` |
   | Portable | `plugins` at the OBS root |

3. In OBS, set the color format to NV12 and select an SDR color space under **Settings → Advanced → Video**. Open **Settings → Output**, select **Advanced** output mode, and choose **QuickSync HEVC (GPU Selection)** as the video encoder. Select the desired **Encoding GPU** in Encoder Settings.

<p align="center">
  <img src="docs/images/encoding-gpu.en-US.png" alt="QuickSync HEVC (GPU Selection) in OBS with Intel UHD Graphics 770 and Intel Arc B580 available in the Encoding GPU list" width="820">
</p>

See the [user guide](docs/guides/user-guide.md) for video format requirements, encoder settings, streaming and recording configuration, and troubleshooting.

## Compatibility

| | Requirements |
| --- | --- |
| Operating system | Windows x64 |
| OBS Studio | 33 or later |
| Encoding device | Intel GPU with a VPL 2.x hardware HEVC implementation and compatible drivers |
| Video format | HEVC Main · 8-bit SDR · NV12 |

Tested with OBS Studio 33.0.3 on Windows 11, using Intel Arc B580 and UHD Graphics 770 for same-adapter and cross-adapter encoding, including recording, Replay Buffer and SRT streaming.

Use an output format or streaming service that supports HEVC. The encoder supports CBR, VBR, CQP and ICQ; on-the-fly bitrate adjustment is not available.

## Under the hood

The plugin uses independent hardware encoding sessions and VPL-managed internal surfaces. On the same GPU, it follows OBS's shared-texture approach with a GPU-side copy into an encoding surface. Across GPUs, it currently uses a staged readback and upload managed by the plugin.

Both paths share the same VPL encoder backend. GPU selection lets you distribute rendering and encoding according to your workload, although cross-adapter frame transfers add overhead. Improving the efficiency of these paths is an ongoing focus of the project.

Read more in the [architecture documentation](docs/architecture.md).

## Performance

Time Spy, Core i5-14600K with Arc B580 rendering, OBS 33.0.3, 1440p60 HEVC ICQ 28 Replay Buffer, HAGS enabled. The v0.1.0 build was tested twice per encoding configuration and once without OBS.

| Encoding configuration | Mean Graphics Score | vs. no OBS | vs. built-in QSV |
| --- | ---: | ---: | ---: |
| No OBS | 14957 | — | — |
| Built-in QSV · B580 | 14575 | −2.55% | — |
| Plugin · B580 | 14566 | −2.61% | −0.06% |
| Plugin · UHD 770 | 13973.5 | −6.58% | −4.13% |

All six OBS runs reported zero render misses and encoding skips during the scored graphics tests. Same-adapter performance was close to built-in QSV, while cross-adapter delivery and encoding on UHD 770 incurred additional end-to-end cost. See the [v0.1.0 performance baseline](docs/research/benchmark-v0.1.0.md) for individual runs, capture coverage, settings, output checks, bitrate and hardware observations.

## Documentation & development

- [User guide](docs/guides/user-guide.md) — installation, configuration and troubleshooting
- [Architecture](docs/architecture.md) — device binding, frame delivery and the encoding backend
- [Build from source](docs/guides/build-and-test.md) — development and distribution
- [Documentation index](docs/README.md) — technical reference and research
- [Contributing](CONTRIBUTING.md) · [Issues](https://github.com/YaoG722/obs-qsv-multiadapter/issues)

## License

[GPL-2.0-or-later](LICENSE). Third-party attribution and licenses are listed in [NOTICE](NOTICE.txt).
