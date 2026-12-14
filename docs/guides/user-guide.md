# User guide

[Project home](../../README.md) · [简体中文](user-guide.zh-CN.md)

## Install the plugin

Download the Windows x64 ZIP from [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases). You only need the package ending in `windows-x64.zip` to install the plugin.

Close OBS, including any instance in the system tray. Extract the ZIP and copy the entire `obs-qsv-multiadapter` folder into the appropriate directory.

| OBS installation | Destination |
| --- | --- |
| Standard | `%ProgramData%\obs-studio\plugins` |
| Portable | `plugins` at the OBS root, alongside `bin`, `core` and `data` |

Create the plugins directory if needed. Windows may ask for administrator permission to copy files into ProgramData. Keep all files from the package together:

```text
plugins/
└── obs-qsv-multiadapter/
    ├── obs-qsv-multiadapter.dll
    ├── data/
    │   └── locale/
    └── (license and notice files)
```

## Select the encoding GPU

1. In **Settings → Advanced → Video**, set **Color Format** to **NV12** and choose an SDR **Color Space**, such as Rec. 709. These video settings apply to OBS as a whole.
2. In **Settings → Output**, set **Output Mode** to **Advanced**.
3. Select **QuickSync HEVC (GPU Selection)** as the video encoder for your desired output.
4. Under **Encoder Settings**, choose an **Encoding GPU**, then apply your settings.

The GPU list identifies integrated (iGPU) and discrete (dGPU) graphics. PCI addresses distinguish GPUs of the same model. On first use, OBS's rendering GPU is preselected if it supports the required hardware encoding. Once you choose a GPU, the plugin uses that saved selection. Stop any active outputs using the encoder before changing its settings.

### Output configuration

| Output | Where to configure the encoder |
| --- | --- |
| Streaming | Choose a service and protocol that accept HEVC under **Settings → Stream**, then select the encoder under **Output → Streaming**. |
| Recording | **Output → Recording**. Use Standard recording and an HEVC-compatible container, such as Hybrid MP4 or MKV. |
| Replay Buffer | Uses the recording encoder. If recording is set to use the stream encoder, it uses that encoder instead. |

For streaming, follow your service's bitrate and keyframe interval requirements. The plugin does not support OBS's dynamic bitrate adjustment. For information on configuring OBS outputs themselves, see the [OBS Knowledge Base](https://obsproject.com/kb/).

## Encoder settings

The general defaults follow OBS's built-in QSV encoder. Choose a rate control mode based on the output and adjust the remaining settings as needed.

![Default encoder settings with UHD Graphics 770 selected, CBR at 5000 Kbps, TU4, three B frames and Low Power set to Auto](../images/encoder-settings.en-US.png)

### Rate control

| Mode | Description |
| --- | --- |
| CBR | Targets a specified bitrate. Commonly used for streaming. Default: 5000 Kbps. |
| VBR | Varies bitrate around a target with a requested maximum. Defaults: 5000 and 6000 Kbps. |
| ICQ | Targets visual quality, letting bitrate vary with the content. Range: 1–51; default: 23. |
| CQP | Sets a base quantization parameter (QP). Range: 1–51; default: 23. |

Both bitrate fields accept 50–200000 Kbps. If the VBR maximum is lower than the target, the plugin requests the target as the peak and keeps your saved value. Short-term bitrate can exceed the requested maximum. Settings that are not used by the selected rate control mode are hidden and retained for later use.

For quality-oriented local recording, ICQ is a useful starting point. Lower ICQ or QP values generally retain more detail and produce larger files. Reassess quality and file size after switching GPUs: equal settings do not necessarily give equal results on different hardware.

### Other settings

| Setting | Description |
| --- | --- |
| Target Usage | Quality/speed trade-off from TU1 to TU7. TU4 (Balanced) is the default. |
| Profile | HEVC Main, for 8-bit video. |
| Keyframe Interval | 0 requests a 240-frame GOP; values 1–20 specify seconds. At 60 fps, 240 frames correspond to four seconds. |
| Latency | Normal (default) and Low request 60 and 30 lookahead frames respectively in CBR/VBR. With ICQ/CQP, the two request identical encoder settings. Ultra-low requests an asynchronous depth of 1 instead of 4 and leaves lookahead at the driver default. Actual delay depends on the driver and output configuration. |
| B Frames | 0–3, default 3. B frames can improve compression at the cost of frame reordering delay. |
| Low Power | Auto (recommended) tries low-power encoding first. On some Intel GPUs this substantially improves encoding throughput. |

The driver may adjust requested parameters to match hardware capabilities. For technical details see [encoder parameter mapping](encoder-settings.md).

## Troubleshooting

**The encoder does not appear.** Make sure OBS is using Advanced output mode and that the selected output supports HEVC. Check the plugin directory for an extra nested folder. Restart OBS and look for `Loading obs-qsv-multiadapter` in the current log.

**The plugin fails to load because MSVCP140 or VCRUNTIME140 is missing or outdated.** Install or update the [Microsoft Visual C++ v14 Redistributable (x64)](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist) and restart OBS.

**A GPU is unavailable or encoding does not start.** Check that Windows detects the selected Intel GPU, that its driver supports hardware HEVC encoding, and that OBS uses NV12 with an SDR color space. If an error refers to texture input, try disabling **Rescale Output**.

**How can I check which GPU is encoding?** Start the output, then open **Help → Log Files → View Current Log**. Find the `obs-qsv-ma:hevc` entry containing `Ready on`; it identifies the encoding GPU for that instance.

**Replay Buffer saves less time than configured.** Higher bitrates fill the available memory faster. Adjust the recording quality or maximum replay memory.

If you [report a problem](https://github.com/YaoG722/obs-qsv-multiadapter/issues/new/choose), include the OBS and plugin versions, GPU models and drivers, output and encoder settings, and relevant log excerpts. Remove personal information and stream keys before sharing logs.

## Update or uninstall

To update, close OBS, move the old plugin folder outside the plugin directory, and copy in the new version. Keep the old folder if you want to roll back.

To uninstall, switch to another encoder in any OBS profiles using the plugin. Close OBS and remove the `obs-qsv-multiadapter` folder from the plugin directory. The built-in Quick Sync encoder is unaffected.
