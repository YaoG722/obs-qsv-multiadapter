# Intel QSV Multi-Adapter for OBS Studio

English · [简体中文](README.zh-CN.md)

**Choose which Intel GPU encodes your recordings and replays, independently of the GPU that renders your OBS scenes.**

With an Intel Arc graphics card and Intel integrated graphics, both GPUs may support Quick Sync Video (QSV). The built-in QuickSync HEVC encoder in OBS 33.0.3 has no device selector. This plugin adds a separate encoder alongside it. You can keep your game and OBS on Arc, record on the integrated GPU, and switch encoding back to Arc in the same menu.

The plugin has its own **Intel VPL 2.x** backend. It binds each encoder session to the physical GPU you choose and uses encoding surfaces managed by VPL.

- **On the same GPU**, the plugin synchronizes access to the texture shared by OBS and copies the frame entirely on the GPU.
- **Across GPUs**, it stages one frame at a time, reads it back when the next frame arrives and uploads it to the encoding GPU. OBS keeps rendering on the original GPU.

Both paths use the same HEVC encoder settings. Moving encoding to another GPU also adds a frame transfer, so the faster choice depends on your system and workload.

![OBS Studio recording settings with the Encoding GPU menu open, showing Intel UHD Graphics 770 and Arc B580](docs/images/encoding-gpu.en-US.jpg)

## Get started

v0.1.0 has not been published yet. The Windows x64 ZIP will be available on [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases). You can also [build from source](docs/guides/build-and-test.md).

After [installing the plugin](docs/guides/recording.md), open **Settings → Output**, set **Output Mode** to **Advanced** and open **Recording**. With **Type** set to **Standard**, choose **QuickSync HEVC (GPU Selection)** under **Video Encoder**, then pick your **Encoding GPU**.

[Recording and Replay Buffer](docs/guides/recording.md#recording-and-replay-buffer) · [Encoder settings](docs/guides/recording.md#encoder-settings) · [Troubleshooting](docs/guides/recording.md#troubleshooting)

## Compatibility

- Windows x64, OBS Studio 33 or later, and an Intel GPU with hardware HEVC encoding available through its Intel VPL 2.x driver runtime.
- HEVC Main with 8-bit SDR video in NV12 format. For H.264, AV1, 10-bit video or HDR, choose another encoder that supports your format.
- Tested on Windows 11 with OBS Studio 33.0.3 at 2560 × 1440, 60 fps. An Arc B580 rendered the scenes and either the B580 or UHD Graphics 770 encoded recordings and replays in Hybrid MP4 with four AAC tracks.

## Development

[Architecture](docs/architecture.md) · [OBS settings and VPL parameters](docs/guides/encoder-settings.md) · [Research and design decisions](docs/README.md) · [Contributing](CONTRIBUTING.md)

[GPL-2.0-or-later](LICENSE) · [Third-party notices](NOTICE.txt)
