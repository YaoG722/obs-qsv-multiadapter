# 01. 本机环境与现有 OBS 工作流基线

> **记录日期**：2026-12-10（UTC+8）  
> **数据性质**：全部通过本机只读采集与 `vpl_probe.exe` 实测获得，未修改任何日常 OBS 配置、插件、驱动或系统设置；已脱敏（不包含直播密钥或个人敏感凭据）。

---

## 1. 硬件、操作系统与驱动现状 [实测事实]

| 项目 | 实测值 |
|---|---|
| 操作系统 | Microsoft Windows 11 专业版 `10.0.26300`（26H2，revision 9974，64-bit） |
| CPU | Intel Core i5-14600K（14 核 20 线程，标称 3494 MHz） |
| 内存 | 31.77 GiB（OBS 日志显示 32535 MB Total） |
| 主显示器 | `G25H4`（`\\.\DISPLAY1`），`2560x1440 @ 250 Hz`，8-bit SDR（`RGB_FULL_G22_NONE_P709`），DPI 125%，连接在 **Arc B580** |
| Windows 游戏特性 | Game Mode: On；Game Bar / Game DVR / Background Recording: Off |

### GPU 适配器与驱动明细 [实测事实]

| DXGI 序号 | 名称 | PCI ID / PnP | 驱动版本与日期 | 显存 | HAGS 实际状态（OBS 日志） | LUID（本次启动） | 备注 |
|---|---|---|---|---|---|---|---|
| `0` | Intel Arc B580 Graphics | `8086:E20B` / `SUBSYS_21151EF7` (`PCI 0000:03:00.0`) | `32.0.101.9175` (2026-11-04) | 11.8 GiB 专用 / 15.9 GiB 共享 | **Enabled**（Driver: Supported） | `0x0000000000015823` | 主卡，OBS D3D11 渲染卡 |
| `1` | Intel UHD Graphics 770 | `8086:A780` / `SUBSYS_D0001458` (`PCI 0000:00:02.0`) | `32.0.101.7095` (2026-11-24) | 128 MiB 专用 / 15.9 GiB 共享 | **Disabled**（Driver: **Unsupported**） | `0x0000000000015C6A` | 11–14 代 legacy 驱动分支 |
| `2` | Intel Arc B580 Graphics | `8086:E20B` / `SUBSYS_21151EF7` | `32.0.101.9175` (2026-11-04) | 11.8 GiB 专用 / 15.9 GiB 共享 | Enabled | `0x000000000001E08B` | **虚拟显示代理副本**（由 `GameViewer Virtual Display Adapter` `ROOT\DISPLAY\0000` v15.6.5.199 引起） |
| `3` | Microsoft Basic Render Driver | `1414:008C` | — | 0 / 15.9 GiB | — | `0x0000000000015C3E` | `DXGI_ADAPTER_FLAG_SOFTWARE (0x2)` |

### 关键环境发现（修正/补充前期认知）

1. **两张 Intel GPU 处于完全不同的驱动分支与 VPL API 版本**：
   - B580：`32.0.101.9175`（Arc 独显分支），`DriverStore` 路径 `iigd_dch_d.inf_amd64_c97642900856f9fd\libmfx64-gen.dll`，VPL API **2.17**。
   - UHD 770：`32.0.101.7095`（11–14 代核显 legacy 分支），`DriverStore` 路径 `iigd_dch.inf_amd64_ca1d801a9a32c684\libmfx64-gen.dll`，VPL API **2.15**。
2. **每张卡的 HAGS 状态不同**：系统开启 HAGS，但 **只有 B580 开启了 HAGS，UHD 770 驱动本身不支持 HAGS（Disabled / Unsupported）**。因此把编码迁移到 UHD 770 时，不仅物理编码引擎分离，编码队列也自然脱离了 B580 的 HAGS 调度域，同时保持系统与 B580 的 HAGS 开启。
3. **本机存在 IDD 虚拟显示器导致的 DXGI 重复适配器**：`GameViewer Virtual Display Adapter` 使 DXGI 枚举出两个 `Intel(R) Arc(TM) B580 Graphics`（`[0]` 与 `[2]`），且二者 **LUID 不同**，但只有 `[0]` 对应真实的 Intel VPL 硬件实现。这直接暴露了 OBS 官方 `obs-qsv-test.exe` 和按名称/PCI ID 简单选卡方案的真实缺陷（详见 [02-ecosystem-and-code-audit.md](02-ecosystem-and-code-audit.md)）。

---

## 2. 本机 OBS 33.0.3 安装与当前工作流 [实测事实]

- **版本**：OBS Studio `33.0.3`（64-bit, Windows，`C:\Program Files\obs-studio\bin\64bit\obs64.exe`），非 Portable 模式，以管理员权限运行。
- **OBS 33 目录布局变化**：官方内置插件已从旧版 `obs-plugins\64bit\` 迁至 `C:\Program Files\obs-studio\core\<plugin-id>\<plugin-id>.dll`（例如 `core\obs-qsv11\obs-qsv11.dll`）。第三方插件目录 `C:\ProgramData\obs-studio\plugins` 与 `%APPDATA%\obs-studio\plugins` 目前均为空（**未安装任何第三方 QSV 插件**）。
- **当前配置（Profile: `录制与回放`）**：
  - 渲染设备：D3D11 on Adapter 0（`Intel(R) Arc(TM) B580 Graphics`），Feature Level `b000`，`NV12 texture support enabled`，`P010 texture support not available`。
  - 视频设置：Canvas `2560x1440` -> Output `2560x1440`，`60 fps`，`NV12`，`Rec. 709 / Partial`，`Bicubic`。
  - 输出模式：`Advanced`，格式 `hybrid_mp4`，4 路音轨（`RecTracks=15`：MIX 160k / SYS 256k / MIC 160k / VC 160k）。
  - 即时回放：`RecRB=true`，**`RecRBTime=18000` 秒（5 小时）**，`RecRBSize=9999 MiB`。
  - 当前视频编码器：`obs_qsv11_hevc`（原生 QSV HEVC 纹理路径），参数：
    `{"rate_control":"ICQ","icq_quality":28,"keyint_sec":2,"bframes":2}`，默认 `target_usage=TU4`、`profile=main`、`latency=normal`。
  - OBS 实际初始化日志（2026-12-10 多次运行一致）：`surf: Texture`, `m_nSurfNum: 11`, `m_nTaskPool: 4`, `major: 2, minor: 17`；模块初始化 `obs_init_module(obs-qsv11.dll)` 耗时 **955–1220 ms**，编码器打开耗时约 **1.35 s**。
- **Lua 脚本**：当前加载的是上游正式版 `Smart_Replay_Mover.lua` **v2.21.1**（`github.com/SlonickLab/Smart-Replay-Mover`，位于 `C:\Program Files\obs-studio\Scripts\Smart_Replay_Mover\`），启动后自动开启 Replay Buffer（修正旧交接文档关于“自维护分支”的过时背景描述，以当前实测为准）。
- **OBS 内置 `avcodec-62.dll` 能力实测**：经 Python `ctypes` 加载 `C:\Program Files\obs-studio\bin\64bit\avcodec-62.dll` 检查 `avcodec_find_encoder_by_name`：
  - `hevc_qsv` / `h264_qsv` / `av1_qsv`：**全部为 `False`（未编译进 OBS 官方 FFmpeg）**。
  - `hevc_nvenc` / `hevc_amf` / `hevc_mf` / `libx264`：均为 `True`。

---

## 3. 本机已具备的开发与性能分析工具链 [实测事实]

无需额外安装重型 SDK，本机已具备完整的编译与性能剖析条件：

- **Visual Studio 18 Community**（MSVC `14.52.37025`，`cl.exe` 19.52.37032.0，`dumpbin.exe`）
- **CMake 4.3.1** + **Ninja**（位于 VS18 CommonExtensions）
- **Windows 10/11 SDK** `10.0.26100.0`
- **Windows Performance Toolkit（WPT）**：已安装于 `C:\Program Files (x86)\Windows Kits\10\Windows Performance Toolkit`（可直接用于后续 P3 阶段的 ETW/WPR/WPA/GPUView 分析）
- **Git**、`gh` CLI、**Python**

> **待后续 P3 阶段按需准备（不修改日常环境）**：OBS 33.0.3 官方 Portable ZIP、`obs-deps` / `libobs` 开发包（用于编译插件 DLL）、PresentMon Console（用于真实游戏帧时间对比）、FFmpeg/ffprobe 独立便携版（用于离线质量/码率/VMAF 分析）。
