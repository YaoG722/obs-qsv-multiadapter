# 05. P1 实现与全链路隔离验证报告

> **验证日期**：2026-12-10（UTC+8）  
> **硬件与软件基线**：Windows 11 26H2 (`10.0.26300`)、Intel Core i5-14600K（UHD Graphics 770 驱动 `32.0.101.7095` / VPL API 2.15）+ Intel Arc B580（驱动 `32.0.101.9175` / VPL API 2.17，**HAGS 开启**）、OBS Studio `33.0.3` Portable（`_sandbox/obs-portable/`，上游 commit `f2aa9ce69`）、`intel/libvpl` 静态链接（固定 commit `ec718e8ede859f16d29c3cdeba3a3025031bc83d`）、FFmpeg/ffprobe 独立软件解码校验。  
> **隔离状态**：全程运行在工作区 `_sandbox/` 内，未修改宿主 OBS 安装目录、日常用户配置、系统驱动或 HAGS 设置。

---

## 1. 构建与二进制边界检查 [实测事实]

- **构建工具链**：Visual Studio 18 MSVC `19.52.37032.0` + CMake `4.3.1` + Ninja（Release x64，`/W4 /EHsc /utf-8`，插件源码 0 警告）。
- **DLL 导出表**（`dumpbin /exports obs-qsv-multiadapter.dll`）：仅导出标准 OBS 33 模块入口 9 个符号（`obs_module_load`, `obs_module_unload`, `obs_module_ver`, `obs_module_set_pointer`, `obs_module_name`, `obs_module_description`, `obs_module_set_locale`, `obs_module_get_string`, `obs_module_free_locale`）。
- **DLL 依赖表**（`dumpbin /dependents` & `/imports:obs.dll`）：仅动态依赖 `obs.dll`（36 个公开导出符号）、Windows 系统库（`d3d11.dll`, `dxgi.dll`, `ADVAPI32.dll`, `KERNEL32.dll`, `ole32.dll`）及标准 MSVC/UCRT；无任何外部 `libvpl.dll` 或 `w32-pthreads.dll` 依赖。
- **插件包结构**：`_sandbox/obs-portable/plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll` + `data/locale/{en-US,zh-CN}.ini`，Portable OBS 33.0.3 启动直接加载并正确显示中文本地化名称 `QuickSync HEVC (多适配器)`。

---

## 2. 单元测试与双卡后端矩阵验证 [实测事实]

### 2.1 纯单元测试 (`qsv_ma_unit_tests.exe`) — **PASS**

覆盖以下全部核心契约：
- 持久化硬件键格式化与合法性解析（含非法 PCI BDF、空值、`"auto"` 拒绝）。
- 三层确定性设备解析：Tier 1 精确匹配、Tier 1 精确物理卡存在但不支持目标 Codec 时立即报错（不落入 Tier 2）、Tier 2 唯一物理型号 PCI 漂移重匹配并产出 `WARNING`、同物理 LUID 多条目去重、同型号多物理卡（即便仅一卡支持 Codec）一律按歧义拒绝（Tier 3）、设备缺失拒绝不静默换卡。
- 首次无配置预选：OBS 渲染在 B580 时预选 UHD 770；渲染在 UHD 770 时预选 B580；OBS 视频未初始化（`nullopt`）时确定性回退至集成 Intel GPU。
- 时间戳 90 kHz 换算：`59.94 fps` (`60000/1001`) 5000 帧 1:1 无损往返及 B 帧负初始 DTS（`-1/-2/-3` 帧）、`frame_rate_divisor=2` (`60/2`) 及 `119.88 fps` (`120000/1001`) 无 `uint16_t` 截断。
- 码流缓冲初始尺寸（`BufferSizeInKB * 1000 * max(1, BRCParamMultiplier)`）与安全翻倍扩容上限保护。
- HEVC Annex-B IDR 参数集逐项检查与补齐：完整包零重写、裸 IDR 注入、`AUD + IDR` 保持 `AUD -> VPS -> SPS -> PPS -> IDR`、`AUD + PPS + IDR`（驱动仅重复 PPS 时）仅补齐缺失的 `VPS`/`SPS` 且零重复 `PPS`。
- `NoProgressBudget` 剩余 60 秒无进展预算（`MFX_WRN_IN_EXECUTION` 不重置计时，真实进展重置计时）。

### 2.2 双卡物理发现与 25 轮实帧启停压测 (`qsv_ma_hw_tests.exe`) — **PASS**

- **适配器发现（Task 2.3）**：仅返回 2 张去重物理 Intel GPU：
  - `Intel(R) UHD Graphics 770 (iGPU, PCI 00:02.0)` — `pci:8086:a780:d0001458@0000:00:02.0`, `implIdx=1`, `API=2.15`, `HEVC=Y AVC=Y AV1=N`
  - `Intel(R) Arc(TM) B580 Graphics (dGPU, PCI 03:00.0)` — `pci:8086:e20b:21151ef7@0000:03:00.0`, `implIdx=0`, `API=2.17`, `HEVC=Y AVC=Y AV1=Y`
  - 自动排除 `GameViewer Virtual Display Adapter` 同名 IDD 虚拟副本与 `Microsoft Basic Render Driver`；B580 渲染场景下默认预选 UHD 770。
- **25 轮实帧编码/关闭压测（Task 3.1）**：每轮实际编码并排空 15 帧、校验全部 VPL 返回值与非零包长：
  - Cycle 5: `handles=191, privateMB=90` -> Cycle 15: `handles=191, privateMB=91` -> Cycle 25: `handles=191, privateMB=92`（暖机后句柄增量 **`+0`**，内存增量 **`+2 MB`**）。

### 2.3 双卡严格编码矩阵 + FFmpeg 独立软件解码 (`Task 3.4`) — **13/13 PASS**

全部用例均校验：所有 VPL API 返回值、非零 `DataLength`、解码序 DTS 严格单调递增、原帧 PTS 1:1 无重复缺失，并通过独立 `ffmpeg -v error -xerror -f hevc` 零错误软件解码验证：

| 用例名 | GPU | 码控 / 关键参数 | 协商生效值 (`LP`/`LA`/`Async`/`IDRInt`) | 输出包 / IDR | FFmpeg 独立解码 |
|---|---|---|---|---|---|
| `uhd_cbr_default_1080p60` | UHD 770 | CBR 5000k, TU4, normal, B=3, stride padding | `ON (16)` / `LA=60` / `Async=4` / `1` | 45 / 1 | `1920x1080`, 45 帧, 0 错 |
| `uhd_vbr_low_b2` | UHD 770 | VBR 8000/12000k, low, B=2 | `ON (16)` / `LA=30` / `Async=4` / `1` | 40 / 1 | `1920x1080`, 40 帧, 0 错 |
| `uhd_cqp_ultralow_b0` | UHD 770 | CQP 24, ultra-low, B=0 | `ON (16)` / `LA=0` / **`Async=1`** / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `uhd_icq28_1440p60` | UHD 770 | ICQ 28, 2560x1440@60, keyint=2, B=2 | `ON (16)` / `LA=0` / `Async=4` / `1` | 60 / 1 | `2560x1440`, 60 帧, 0 错 |
| `b580_cbr_default_la_fallback` | Arc B580 | CBR 5000k, normal, B=3 | `ON (16)` / `LA=60->0` (有界降级+WARN) / `4` / `1` | 45 / 1 | `1920x1080`, 45 帧, 0 错 |
| `b580_vbr` | Arc B580 | VBR 8000/12000k, low, B=2 | `ON (16)` / `LA=30->0` (有界降级+WARN) / `4` / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `b580_cqp_ultralow` | Arc B580 | CQP 24, ultra-low, B=0 | `ON (16)` / `LA=0` / **`Async=1`** / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `b580_icq28` | Arc B580 | ICQ 28, normal, B=2 | `ON (16)` / `LA=0` / `Async=4` / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `uhd_5994fps_scaled_1600x900_b3` | UHD 770 | `60000/1001` fps, `1600x900` (非 16 对齐), B=3 | `ON (16)` / 负初始 DTS / 单调 DTS / 1:1 PTS | 75 / 2 | `1600x900`, 75 帧, 0 错 |
| `uhd_repeat_headers_3gops` | UHD 770 | `repeat_headers=true`, 30fps, keyint=1, 100 帧 | 4 个 IDR 均精确含 1 VPS + 1 SPS + 1 PPS（顺序完好） | 100 / 4 | `1280x720`, 100 帧, 0 错 |
| `uhd_repeat_headers_from_idr2` | UHD 770 | 从第 2 个 IDR 截断起播（**不拼接 extra_data**） | 独立可解码 | 70 | `1280x720`, 70 帧, 0 错 |
| `uhd_repeat_headers_from_idr3` | UHD 770 | 从第 3 个 IDR 截断起播（**不拼接 extra_data**） | 独立可解码 | 40 | `1280x720`, 40 帧, 0 错 |
| `uhd_post_fatal_restart` | UHD 770 | 模拟故障态 `Close()` 耗时 **12 ms** 后重启 | 跳过二次 60s 等待并干净重启编码 | 20 / 1 | `1280x720`, 20 帧, 0 错 |

---

## 3. 真实 `libobs` 33.0.3 宿主集成与共存验证 (`Task 4.2` / `4.3`) — **PASS**

在 `_sandbox/obs-portable/bin/64bit/` 下直接加载真实 `libobs-d3d11.dll`（Arc B580 渲染、HAGS 开启）、官方 `obs-qsv11.dll` 与本插件 `obs-qsv-multiadapter.dll` 验证：
- **同进程官方 `obs_qsv11_hevc` + `obs_qsv_ma_hevc` 并发双路编码（Q3）**：同时在 `2560x1440@60` 运行 2.5s，`obs_qsv_ma_hevc`（UHD 770）产出 `143` 包（`2` IDR, `dtsMonotonic=1`, `firstPTS=0, lastPTS=144`），官方 `obs_qsv11_hevc`（B580）产出 `147` 包（`2` IDR, `dtsMonotonic=1`, `firstPTS=0, lastPTS=146`），正常停止尾部差 `4` 帧（与 `AsyncDepth=4` 管线一致），双方独立关闭且 `obs_shutdown()` 干净卸载。
- **GPU 持久化与失效键保护（B3）**：
  - 首次未保存配置经 `obs_properties_apply_settings` 后，自动将 `adapter_id` 具象化为用户值 `pci:8086:a780:d0001458@0000:00:02.0`。
  - 已保存不可用键 `pci:8086:dead:12345678@0000:09:00.0` 在 UI 下拉中保留为 `[不可用] pci:8086:dead:12345678@0000:09:00.0` 且不被回调改写；尝试启动时返回失败并通过 `obs_encoder_set_last_error()` 输出清晰报错，绝不静默换卡。
- **输入格式边界（S1）**：`VIDEO_FORMAT_BGRA` 8-bit SDR 经 `get_video_info` 请求 `NV12` 正常转换编码（40 包）；`VIDEO_FORMAT_P010` + `VIDEO_CS_2100_PQ` 在创建期清晰拦截并返回本地化报错。
- **实时 VBR / CQP smoke & 共享编码器**：`VBR`（52 包，`LA=30`）、`CQP`（53 包）均正常编码；双输出共享同一 `obs_qsv_ma_hevc` 时，先停止输出 A（52 包），输出 B 持续从 52 包平滑增长至 112 包且 `dtsMonotonic=1`。

---

## 4. Portable OBS 33.0.3 端到端录制、回放与 52 轮稳定性压测 (`Task 4.3` / `4.4`) — **PASS**

在真实 `obs64.exe --portable`（`2560x1440@60 NV12`, `Rec. 709 / Partial`, 4 音轨 `RecTracks=15`, `hybrid_mp4` + `replay_buffer`, `ICQ=28`, `TU4`, `keyint=2`, `bframes=2`, `low_power=auto`, HAGS 开启）下全自动执行：

1. **WDDM 内核 GPU 引擎归属核实（`gdi32!D3DKMTQueryStatistics` + OBS 日志）**：
   - 持续编码期间 3 秒采样增量：
     - **UHD 770 (`LUID 0x15C6A`)**：`node1`（Video Encode 引擎）从 `1578.4 ms -> 3406.9 ms`（**`+1828.5 ms`**），`node0` 从 `295.2 ms -> 609.3 ms`。
     - **Arc B580 (`LUID 0x15823`)**：`node0`（3D 渲染）从 `2731.4 ms -> 3164.2 ms`（`+432.8 ms`），而 `node5`（Video Encode）保持 **`0.3 ms -> 0.3 ms`（`+0.0 ms`）**。
   - OBS 日志确认绑定 `Intel(R) UHD Graphics 770`、`API=2.15`、`platformDeviceId=0xa780`、`D3D11 LUID=0x15c6a`、`LowPower=ON (VDENC)`；单次编码器初始化耗时 ~**28 ms**（对比官方 `obs-qsv11` 约 1350 ms），单帧 `encode()` 中位数耗时 **2.20 ms**（P99 **4.21 ms**）。
2. **录制与回放分离 + 共享编码器并发（均经 `ffprobe` + `ffmpeg -xerror` 全量软件解码校验）**：
   - 独立录制（`mp4_output` Hybrid MP4）：`295` 视频包、`4` 音轨、`4.917s / 4.885s`、首帧 IDR `K__`、DTS 单调、0 解码错。
   - 独立回放（`replay_buffer` / `obs-ffmpeg-mux`）：`266` 视频包、`4` 音轨、`4.433s / 4.416s`、首帧 IDR `K__`、DTS 单调、0 解码错。
   - 共享编码器并发（录制 + 回放共用 `obs_qsv_ma_hevc`）：录制中途停止（`164` 视频包、`2.733s`）后，回放保持活动并继续保存（`705` 视频包、`11.750s`），两份成片均 4 音轨、0 解码错。
3. **15 秒受控 1440p60 持续负载**：
   - `895` 视频包（`14.917s / 14.891s`，4 音轨，0 解码错），**`outputSkippedFrames = 0`**、**`renderSkippedFrames = 0 / 930`**、`activeFps = 60.00`、`avgRenderMs = 1.28 ms`。
4. **单进程 52 轮真实 OBS Replay Buffer 启停与保存重启压测**：
   - **实施过程中捕获并修复的实机问题**：初版 `VplEncoder::Close()` 在 OBS 正常 `destroy()` 时未提交 `NULL` 表面 flush 内部重排表面即直接 `MFXVideoENCODE_Close`，经 A/B 对照（`obs_x264` `+2.00` 句柄/轮 vs 初版 `obs_qsv_ma_hevc` `+3.00` 句柄/轮）及独立 `NO-DRAIN` vs `WITH-DRAIN` 复现（`+20/20` 轮 vs `0/20` 轮），定位到 Intel VPL 2.15 驱动在未 flush 重排表面关闭时每会话残留 `+1` 内核句柄。在 `VplEncoder::Close()` 普通停止路径补入有界内部 flush（1000 ms 预算，丢弃字节不向 OBS 发包；`m_fatalError` 态跳过）后，独立 `NO-DRAIN` 降至严格 **`0/20` 轮**。
   - 修复后单 OBS 进程 52 轮实测趋势（暖机后 Cycle 5 -> Cycle 52，共 47 轮）：
     - 句柄数：`1897 -> 1982`（`+1.81`/轮，低于同机 OBS 33.0.3 `obs_x264` 自身基线 `+2.00`/轮，本插件增量约 **`0.00`/轮**）
     - 线程数：`41 -> 40`（**`-1`**）
     - 私有内存：`430.0 MB -> 423.7 MB`（**`-6.3 MB`**）
     - Cycle 1 / 10 / 25 / 40 / 52 保存的 5 份回放 `.mp4` 均通过 `ffprobe` + `ffmpeg -xerror` 校验（4 音轨、首帧关键帧 `K__`、音画同步）。
   - **OBS 正常退出**：退出码 `0`，日志确认 `[obs-qsv-ma] Unloading obs-qsv-multiadapter and releasing VPL loader`，无崩溃。
