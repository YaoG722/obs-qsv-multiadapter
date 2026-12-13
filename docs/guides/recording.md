# Recording and Replay Buffer guide

[Project home](../../README.md) · [简体中文](recording.zh-CN.md)

## Installation

Get the Windows x64 plugin package from [Releases](https://github.com/YaoG722/obs-qsv-multiadapter/releases) (the first release is in preparation). Choose the archive ending in `windows-x64.zip`; the companion `source.zip` is for building the plugin.

Exit OBS, including any instance in the system tray. Extract the ZIP and copy the entire `obs-qsv-multiadapter` folder into the location below. Create the `plugins` folder if needed.

| OBS 33 setup | Where to put the folder |
|---|---|
| Standard installation | Enter `%ProgramData%\obs-studio\plugins` in the File Explorer address bar. |
| Portable mode | Use `plugins` in the OBS portable folder, alongside `bin`, `core` and `data`. |

Windows may ask for administrator permission to copy files into `%ProgramData%`. The installed folder should look like this. Keep the accompanying license and other text files.

```text
plugins/
└── obs-qsv-multiadapter/
    ├── obs-qsv-multiadapter.dll
    ├── data/
    │   └── locale/
    └── …
```

The plugin requires the x64 Visual C++ runtime. If OBS reports a missing `MSVCP140` or `VCRUNTIME140` DLL, install or update the [Microsoft Visual C++ v14 Redistributable for x64](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170) and restart OBS.

## Recording and Replay Buffer

### Configure recording

These steps cover local recording and Replay Buffer. Streaming has not been tested. Your service and output settings determine whether OBS offers HEVC for streaming. The plugin cannot change bitrate during a stream.

1. Open OBS and check **Settings → Advanced → Video**. Use **NV12** for **Color Format** and an SDR **Color Space** such as Rec. 709. These settings also affect other outputs, including streams.
2. In **Settings → Output**, set **Output Mode** to **Advanced**. Open **Recording**, set **Type** to **Standard** and choose a recording format that supports HEVC, such as Hybrid MP4.
3. Under **Video Encoder**, choose **QuickSync HEVC (GPU Selection)**. Scroll down to **Encoder Settings** and choose your **Encoding GPU**. The list identifies integrated (iGPU) and discrete (dGPU) graphics. The PCI address distinguishes cards of the same model.
4. Click **OK** and start a recording. Stop it and play back a section with movement and sound.

The first time you use the plugin, it preselects the OBS rendering GPU if it supports Intel HEVC encoding through VPL. If OBS renders on Arc and you want integrated graphics to encode, select the integrated GPU here. Stop recording and Replay Buffer before changing GPUs.

### Use Replay Buffer

To save recent gameplay, select **Enable Replay Buffer** under **Settings → Output → Replay Buffer**. Set **Maximum Replay Time** and, when shown, **Maximum Memory**. Click **Start Replay Buffer** in the main window. After the moment you want to keep, click **Save Replay** beside the buffer control or assign a shortcut in **Settings → Hotkeys**. Replay Buffer uses the recording encoder selected above.

## Encoder settings

The general defaults follow the built-in QSV encoder. For local recordings, try **ICQ** with **ICQ Quality 23**, **TU4 (Balanced)** and **Low Power → Auto**. Lower the ICQ value if fine details look soft, or raise it if files are too large. Try a similar scene again after switching GPUs.

| Rate Control | What to set |
|---|---|
| CBR | The default mode targets a steady bitrate, initially 5000 Kbps. |
| VBR | Set a target and a maximum, initially 5000 and 6000 Kbps. If the maximum is lower, the plugin requests the target as the maximum and keeps your saved settings. Short bursts can exceed this rate. |
| ICQ | Vary bitrate with scene complexity to maintain visual quality. Choose 1–51, initially 23. |
| CQP | Set the base quantization parameter (QP) from 1–51, initially 23. Lower values usually retain more detail. |

Both bitrate fields accept 50–200000 Kbps. Switching modes hides the fields you no longer need and keeps their values for when you switch back.

| Setting | How to choose |
|---|---|
| Target Usage | TU1 favors quality, TU7 favors speed and the default TU4 balances both. |
| Profile | HEVC Main is the only option for this 8-bit SDR encoder. |
| Keyframe Interval | The default 0 requests 240 frames, about four seconds at 60 fps. Enter 1–20 for an interval in seconds. |
| Latency | With CBR or VBR, Normal (default) requests 60 frames of lookahead and Low requests 30. The driver may adjust this. With ICQ or CQP, both request the same encoder parameters. Ultra-low requests an asynchronous depth of 1 instead of 4. Actual delay also depends on frame reordering and output buffering. |
| B Frames | Choose 0–3, initially 3. B frames can improve compression and add delay. |
| Low Power | Keep Auto to try Low Power first. It can substantially increase throughput on some GPUs and may change file size. |

<!-- Add encoder-settings.en-US.png here with a caption identifying the default CBR example. -->

## Troubleshooting

**The encoder is missing.** Check that Output Mode is Advanced and Recording Type is Standard. Look for a duplicate folder inside `plugins\obs-qsv-multiadapter`. Restart OBS and check the log for `Loading obs-qsv-multiadapter`.

**Which GPU is encoding?** After starting a recording, open **Help → Log Files → View Current Log**. Search for `Ready on` in a line marked `obs-qsv-ma:hevc`. It names the GPU used for that output. The device list at startup shows all detected candidates.

**The GPU is unavailable or recording fails to start.** Select an available Encoding GPU. If the list is empty, check that Windows detects the GPU and the Intel driver supports hardware HEVC encoding. For format errors, check NV12 and SDR, then try setting **Rescale Output** to **Disabled** on the Recording tab.

**The replay is shorter than expected.** Higher bitrates fill the same memory budget faster. Two GPUs can produce different bitrates at the same ICQ setting. Try a higher ICQ value or increase Maximum Memory if you have room.

If you [report a problem](https://github.com/YaoG722/obs-qsv-multiadapter/issues/new/choose), include OBS and plugin versions, GPUs, drivers, recording settings and steps to reproduce. Remove usernames, personal paths, stream keys and other private information before sharing any log excerpts.

## Updating and removing the plugin

To upgrade, close OBS and move the old plugin folder outside the plugins directory. Copy in the new folder. To roll back, close OBS and restore the saved folder in its place.

To return to the built-in encoder, select **QuickSync HEVC** and save your settings. Before uninstalling, switch to another encoder in every profile that uses this plugin. Exit OBS and remove only `plugins\obs-qsv-multiadapter`.
