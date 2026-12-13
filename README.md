# Intel QSV Multi-Adapter for OBS Studio

Choose which Intel GPU encodes HEVC while OBS keeps rendering on its existing GPU. For example, run a game and OBS on an Intel Arc card and assign recording to integrated Intel graphics. You can also encode on the render GPU. Official Quick Sync stays available alongside the plugin.

**0.1.0 is under review.** No release has been published yet. [简体中文使用说明](docs/README.md) · [Build from source](docs/guides/build-and-test.md)

## Try a recording

1. Use Windows x64, OBS Studio 33+ and an Intel GPU with a working VPL 2.x hardware HEVC implementation. Use **NV12, 8-bit SDR** under Settings → Advanced → Video. Changing the color format affects other outputs. Try a separate Portable installation first.
2. Close OBS. Copy the entire built `obs-qsv-multiadapter` folder into `plugins` at the Portable root. For an installed OBS, the [OBS 33 Windows loader](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/plugin-manager/PluginModuleLoader_Windows.cpp#L41-L47) uses `%ProgramData%\obs-studio\plugins`. Inside the plugin folder, the DLL and `data` should be side by side.
3. Open Settings → Output, switch Output Mode to **Advanced**, and choose **Standard** under Recording. Select **QuickSync HEVC (Multi-Adapter)** as the video encoder. Choose **Intel Encoding GPU** by model and PCI address. Apply, reopen and confirm the selection.
4. Record a short clip and check playback before relying on Replay Buffer. Try ICQ for quality-based recording. Lower values usually increase quality and file size. The same value can produce different results on another GPU. [Settings and diagnostics](docs/guides/encoder-settings.md)

If recording fails, check the current OBS log for `obs-qsv-ma`, confirm the GPU is still present and reselect it if necessary. Use NV12 SDR with an active GPU texture and try without output rescaling. The plugin will not silently switch GPU models.

To upgrade, close OBS and replace the complete plugin folder. Keep a copy outside the plugin search path. To roll back, restore that copy. To uninstall, select another encoder in affected profiles first, close OBS and remove only this plugin’s folder.

## How frames reach the encoder

OBS already supports heterogeneous graphics systems. This plugin gives users with multiple Intel GPUs explicit control over the QSV device. Its independent Intel VPL 2.x backend matches physical adapters, binds each session to its own D3D11 device and uses VPL-managed encoding surfaces.

One encoder entry compares the actual render and target adapters. On the same GPU it synchronizes access to the shared texture and copies on the GPU. Across adapters it stages one frame for readback on the next callback and uploads to the target. This transfer costs time and bandwidth. Offloading encoding may help a particular workload or slow it down. [Architecture](docs/architecture.md)

## Compatibility and limits

The [accepted baseline](docs/research/cross-adapter/production-candidate.md) used OBS 33.0.3 on Windows 11 with Arc B580 rendering and either B580 or UHD 770 encoding. It covered 1440p60 recording and four-track Hybrid MP4 replay. Other devices, versions and streaming workflows have less evidence. Driver calls can block. Long buffers near five hours or 9999 MiB remain untested. Save-time hitches are still under observation.

Only HEVC Main is available. AVC, AV1, P010/Main10, HDR and live bitrate changes are outside this version.

[Contributing](CONTRIBUTING.md) · [Documentation and research](docs/README.md) · [GPL-2.0-or-later](LICENSE) · [Dependency and distribution notes](docs/guides/build-and-test.md#distribution)
