# 05. P1 实现与全链路隔离验证报告

> **验证日期**：2026-12-10（UTC+8，含 P1 代码审查修订与纯净对照组句柄归因复测）  
> **硬件与软件基线**：Windows 11 26H2 (`10.0.26300`)、Intel Core i5-14600K（UHD Graphics 770 驱动 `32.0.101.7095` / VPL API 2.15）+ Intel Arc B580（驱动 `32.0.101.9175` / VPL API 2.17，**HAGS 开启**）、OBS Studio `33.0.3` Portable（纯净版 `_sandbox/obs-clean/` 与插件测试版 `_sandbox/obs-portable/`，上游 commit `f2aa9ce69`）、`intel/libvpl` 静态链接（固定 commit `ec718e8ede859f16d29c3cdeba3a3025031bc83d`）、FFmpeg/ffprobe 独立软件解码校验。  
> **隔离状态**：全程运行在工作区 `_sandbox/` 内，未修改宿主 OBS 安装目录、日常用户配置、系统驱动或 HAGS 设置。  
> **可复现测试资产**：见 `tests/unit_tests.cpp`、`tests/hw_matrix_tests.cpp`、`tests/integration/`（`obs_host_test.cpp`、`handle_diff_tool.cpp`、`run_portable_obs_suite.py` 及 `tests/integration/README.md`）。

---

## 1. 构建与二进制边界检查 [实测事实]

- **构建工具链**：Visual Studio 18 MSVC `19.52.37032.0` + CMake `4.3.1` + Ninja（Release x64，`/W4 /EHsc /utf-8`，本项目 `src/` 与 `tests/` 源码 **0 警告**）。
- **CMake 依赖门禁**：默认 `OBS_QSV_MA_BACKEND_ONLY=OFF` 强制要求构建 `obs-qsv-multiadapter.dll`（缺失 OBS 33 头文件或 `obs.lib` 时直接 `FATAL_ERROR`，仅在显式指定 `-DOBS_QSV_MA_BACKEND_ONLY=ON` 时允许跳过 DLL）。
- **DLL 导出表**（`dumpbin /exports obs-qsv-multiadapter.dll`）：仅导出标准 OBS 33 模块入口 9 个符号（`obs_module_load`, `obs_module_unload`, `obs_module_ver`, `obs_module_set_pointer`, `obs_module_name`, `obs_module_description`, `obs_module_set_locale`, `obs_module_get_string`, `obs_module_free_locale`）。
- **DLL 依赖表**（`dumpbin /dependents obs-qsv-multiadapter.dll`）：仅动态依赖 `obs.dll`、Windows 系统库（`d3d11.dll`, `dxgi.dll`, `ADVAPI32.dll`, `KERNEL32.dll`, `ole32.dll`）及标准 MSVC/UCRT；静态链接 `libvpl`，无任何外部 `libvpl.dll` 或 `w32-pthreads.dll` 依赖。
- **异常安全边界**：`VplEncoder::Close()`、`~VplEncoder()`、`VplRuntime::NotifySessionClosed()`/`Shutdown()` 均声明 `noexcept`；全部 OBS C-ABI 回调函数（`obs_module_load`/`unload`、编码器生命周期/编码/属性回调）外层均设置 `try/catch` 与非分配日志兜底，避免 C++ 异常跨越 C ABI。
- **插件包结构**：`_sandbox/obs-portable/plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll` + `data/locale/{en-US,zh-CN}.ini`，Portable OBS 33.0.3 启动直接加载并正确显示中文本地化名称 `QuickSync HEVC (多适配器)`。

---

## 2. 单元测试与双卡后端矩阵验证 [实测事实]

### 2.1 纯单元测试 (`qsv_ma_unit_tests.exe`) — **PASS**

覆盖以下全部核心契约（均不依赖 GPU 驱动）：
- **持久化键与 NV12 维度校验**：持久化硬件键格式化与合法性解析（拒绝非法 PCI BDF、空值、`"auto"`）；`ValidateNv12Dimensions` 拒绝奇数尺寸、小于 16 或对齐后超过 `uint16_t` 上界的宽高。
- **三层确定性设备解析与非合并去重**：Tier 1 精确匹配、Tier 1 精确物理卡存在但不支持目标 Codec 时立即报错（不落入 Tier 2）、Tier 2 唯一物理型号 PCI 漂移重匹配并产出 `WARNING`、同物理 LUID 多 VPL 实现条目择优单选（**不跨 `implIdx` 做 OR 能力合并**）、同型号多物理卡（即便仅一卡支持 Codec）一律按歧义拒绝（Tier 3）、设备缺失拒绝不静默换卡。
- **首次无配置预选**：OBS 渲染在 B580 时预选 UHD 770；渲染在 UHD 770 时预选 B580；OBS 视频未初始化（`nullopt`）时确定性回退至集成 Intel GPU。
- **时间戳 90 kHz 换算**：`59.94 fps` (`60000/1001`) 5000 帧 1:1 无损往返及 B 帧负初始 DTS（`-1/-2/-3` 帧）、`frame_rate_divisor=2` (`60/2`) 及 `119.88 fps` (`120000/1001`) 无 `uint16_t` 截断。
- **码流缓冲与 HEVC IDR 注入**：初始尺寸计算（`BufferSizeInKB * 1000 * max(1, BRCParamMultiplier)`）与安全翻倍上限保护；HEVC Annex-B IDR 逐项检查（完整包零重写、裸 IDR 注入、`AUD + IDR` 保持 `AUD -> VPS -> SPS -> PPS -> IDR`、`AUD + PPS + IDR` 仅补齐缺失 `VPS`/`SPS` 且零重复 `PPS`）。
- **异步状态机与 `syncp` 所有权注入测试（`VplOps` 桩件）**：
  - `MFX_WRN_DEVICE_BUSY` 返回已知在途 `syncp` 时按 FIFO 顺序排空 `0..pos` 保持解码序，绝不覆盖空闲槽位；
  - `MFX_WRN_DEVICE_BUSY` 返回未知外部 `syncp` 时仅作等待屏障 `SyncOperation`（不绑定空闲槽、不伪造输出包、不刷新无进展预算，持续未知 `BUSY` 在预算耗尽后触发致命错误）；
  - `MFX_WRN_IN_EXECUTION` 保持槽位 `inFlight` 且不重置无进展计时，后续 `MFX_ERR_NONE` 正常完成；
  - 严格拒绝 `EncodeFrameAsync == MFX_ERR_NONE && syncp == nullptr` 与 `SyncOperation == MFX_ERR_NONE && DataLength == 0`。

### 2.2 双卡物理发现、`NO-DRAIN`/`WITH-DRAIN` 与部分初始化失败压测 (`qsv_ma_hw_tests.exe`) — **PASS**

- **适配器发现（Task 2.3）**：仅返回 2 张去重物理 Intel GPU：
  - `Intel(R) UHD Graphics 770 (iGPU, PCI 00:02.0)` — `pci:8086:a780:d0001458@0000:00:02.0`, `implIdx=1`, `API=2.15`, `HEVC=Y AVC=Y AV1=N`
  - `Intel(R) Arc(TM) B580 Graphics (dGPU, PCI 03:00.0)` — `pci:8086:e20b:21151ef7@0000:03:00.0`, `implIdx=0`, `API=2.17`, `HEVC=Y AVC=Y AV1=Y`
  - 自动排除 `GameViewer Virtual Display Adapter` 同名 IDD 虚拟副本与 `Microsoft Basic Render Driver`；B580 渲染场景下默认预选 UHD 770。
- **双卡 25 轮 `NO-DRAIN`（OBS `destroy()` 真实停止路径）与 `WITH-DRAIN` 压测 + 20 轮部分初始化失败压测（Task 3.1 / B2）**：

| 压测项 | 轮次 | 停止路径 | 句柄变化 (`c5 -> end`) | 句柄增量 | 私有内存变化 (`c5 -> end`) | `ActiveSessionCount` |
|---|---|---|---|---|---|---|
| `UHD770_ICQ_B2_WithDrain` | 25 | `WITH-DRAIN` | `191 -> 191` | **`0`** | `+2 MB` | `0` |
| `UHD770_ICQ_B2_NoDrain` | 25 | `NO-DRAIN`（OBS `destroy`） | `191 -> 191` | **`0`** | `-27 MB` | `0` |
| `ArcB580_ICQ_B2_NoDrain` | 25 | `NO-DRAIN`（OBS `destroy`） | `191 -> 191` | **`0`** | `+60 MB` | `0` |
| `ArcB580_CBR_LAFallback_NoDrain` | 25 | `NO-DRAIN`（含 LA 有界重试） | `191 -> 191` | **`0`** | `+1 MB` | `0` |
| `PartialInit_Cleanup`（非法维度/不完整 Init） | 20 | 失败 RAII 清理 | `191 -> 191` (`c5->c20`) | **`0`** | 平稳 | **`0`** |

> 注：以上 `NO-DRAIN` 压测在 `Close()` 前主动保留在途与重排未排空帧，真实覆盖 OBS `destroy()` 在未调用 `Drain()` 时执行内部有界 flush（1000 ms 预算）并释放全部 VPL 与 D3D11 资源的路径，双卡及 Arc LA 回退重试路径均为严格 **`handle_delta = 0`**。

### 2.3 双卡严格编码矩阵 + FFmpeg 独立软件解码 (`Task 3.4`) — **15 份码流解码检查全部 PASS**

共 13 个真实硬件编码用例（其中 `uhd_repeat_headers_3gops` 另导出 2 份从第 2、第 3 个 IDR 截断起播的独立裸码流，共 **15 份 `.h265` 码流**），全部校验 VPL 返回值、非零 `DataLength`、解码序 DTS 严格单调递增、原帧 PTS 1:1 无重复缺失，并通过独立 `ffmpeg -v error -xerror -f hevc` 零错误软件解码验证：

| 用例 / 码流 | GPU | 码控 / 关键参数 | 协商生效值 (`LP`/`LA`/`Async`/`IDRInt`) | 输出包 / IDR | FFmpeg 独立解码 |
|---|---|---|---|---|---|
| `uhd_cbr_default_1080p60` | UHD 770 | CBR 5000k, TU4, normal, B=3, stride padding | `ON (16)` / `LA=60` / `Async=4` / `1` | 45 / 1 | `1920x1080`, 45 帧, 0 错 |
| `uhd_vbr_low_b2` | UHD 770 | VBR 8000/12000k, low, B=2 | `ON (16)` / `LA=30` / `Async=4` / `1` | 40 / 1 | `1920x1080`, 40 帧, 0 错 |
| `uhd_cqp_ultralow_b0` | UHD 770 | CQP 24, ultra-low, B=0 | `ON (16)` / `LA=0` / **`Async=1`** / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `uhd_icq28_1440p60` | UHD 770 | ICQ 28, 2560x1440@60, keyint=2, B=2 | `ON (16)` / `LA=0` / `Async=4` / `1` | 60 / 1 | `2560x1440`, 60 帧, 0 错 |
| `uhd_lowpower_off_vme`（真机实测） | UHD 770 | ICQ 28, **`low_power=off`** | **`OFF (32, VME)`** / `LA=0` / `Async=4` / `1` | 30 / 1 | `1280x720`, 30 帧, 0 错 |
| `b580_lowpower_off_override`（真机实测） | Arc B580 | ICQ 28, **`low_power=off`** | **`ON (16, 驱动覆盖 + WARN)`** / `LA=0` / `Async=4` / `1` | 30 / 1 | `1280x720`, 30 帧, 0 错 |
| `b580_cbr_default_la_fallback` | Arc B580 | CBR 5000k, normal, B=3 | `ON (16)` / `LA=60->0` (有界降级+WARN) / `4` / `1` | 45 / 1 | `1920x1080`, 45 帧, 0 错 |
| `b580_vbr` | Arc B580 | VBR 8000/12000k, low, B=2 | `ON (16)` / `LA=30->0` (有界降级+WARN) / `4` / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `b580_cqp_ultralow` | Arc B580 | CQP 24, ultra-low, B=0 | `ON (16)` / `LA=0` / **`Async=1`** / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `b580_icq28` | Arc B580 | ICQ 28, normal, B=2 | `ON (16)` / `LA=0` / `Async=4` / `1` | 30 / 1 | `1920x1080`, 30 帧, 0 错 |
| `uhd_5994fps_scaled_1600x900_b3` | UHD 770 | `60000/1001` fps, `1600x900` (非 16 对齐), B=3 | `ON (16)` / 负初始 DTS / 单调 DTS / 1:1 PTS | 75 / 2 | `1600x900`, 75 帧, 0 错 |
| `uhd_repeat_headers_3gops` | UHD 770 | `repeat_headers=true`, 30fps, keyint=1, 100 帧 | 4 个 IDR 均精确含 1 VPS + 1 SPS + 1 PPS（顺序完好） | 100 / 4 | `1280x720`, 100 帧, 0 错 |
| ↳ `uhd_repeat_headers_from_idr2`（截断码流） | UHD 770 | 从第 2 个 IDR 截断起播（**不拼接 extra_data**） | 独立可解码 | 70 | `1280x720`, 70 帧, 0 错 |
| ↳ `uhd_repeat_headers_from_idr3`（截断码流） | UHD 770 | 从第 3 个 IDR 截断起播（**不拼接 extra_data**） | 独立可解码 | 40 | `1280x720`, 40 帧, 0 错 |
| `uhd_post_fatal_restart`（模拟故障态） | UHD 770 | 注入故障态 `Close()` 耗时 **12 ms** (`normalFlushAttempted=0`) 后重启 | 跳过二次 60s 等待并干净重启编码（注：为状态机模拟故障，非真实 GPU 硬件挂死） | 20 / 1 | `1280x720`, 20 帧, 0 错 |

---

## 3. 真实 `libobs` 33.0.3 宿主集成与共存验证 (`qsv_ma_obs_host_test.exe`, `Task 4.2` / `4.3`) — **PASS**

在 `_sandbox/obs-portable/bin/64bit/` 下直接加载真实 `libobs-d3d11.dll`（Arc B580 渲染、HAGS 开启）、官方 `obs-qsv11.dll` 与本插件 `obs-qsv-multiadapter.dll` 执行 6 项集成测试（全部实测通过）：
1. **GPU 持久化与失效键保护（B3）**：首次未保存配置经 `obs_properties_apply_settings` 后，自动将 `adapter_id` 具象化为用户值 `pci:8086:a780:d0001458@0000:00:02.0`；已保存不可用键 `pci:8086:dead:12345678@0000:09:00.0` 在 UI 下拉中保留为 `[Unavailable]` / `[不可用]` 且不被回调改写，启动时返回失败并通过 `obs_encoder_set_last_error()` 输出清晰报错，绝不静默换卡。
2. **同进程官方 `obs_qsv11_hevc` + `obs_qsv_ma_hevc` 并发双路编码（Q3）**：同时在 `2560x1440@60` 运行 2.5s，`obs_qsv_ma_hevc`（UHD 770）产出 `143` 包（`2` IDR, `dtsMono=1`, `lastPTS=144`），官方 `obs_qsv11_hevc`（B580）产出 `147` 包（`2` IDR, `dtsMono=1`, `lastPTS=146`），双方独立关闭且 `obs_shutdown()` 干净卸载。
3. **共享编码器并发（S3）**：双输出共享同一 `obs_qsv_ma_hevc`，先停止输出 A（`52` 包），输出 B 持续从 `52` 包平滑增长至 `112` 包且 `dtsMono=1`。
4. **真实 `obs_encoder_set_frame_rate_divisor(enc, 2)` 实测（Q2）**：在真实 60 fps `libobs` 管线下对编码器设置 `frame_rate_divisor=2`，协商日志确认 `2560x1440 @60/2, divisor=2`、`1.5s` 输出 `39` 包、`allEvenPts=1`、`dtsMono=1`。
5. **实时 VBR / CQP 烟雾验证**：`VBR`（`53` 包，`LA=30`）、`CQP`（`53` 包）均 `dtsMono=1`。
6. **输入格式边界（S1）**：`VIDEO_FORMAT_BGRA` 8-bit SDR 经 `get_video_info` 请求 `NV12` 正常转换编码（`40` 包）；`VIDEO_FORMAT_P010` + `VIDEO_CS_2100_PQ` 在创建期清晰拦截并返回本地化报错。

---

## 4. Portable OBS 33.0.3 端到端录制与回放验证 (`run_portable_obs_suite.py --mode e2e`, `Task 4.3`) — **PASS**

在真实 `obs64.exe --portable`（`2560x1440@60 NV12`, `Rec. 709 / Partial`, 4 音轨 `RecTracks=15`, `hybrid_mp4` + `replay_buffer`, `ICQ=28`, `TU4`, `keyint=2`, `bframes=2`, `low_power=auto`, HAGS 开启）下全自动执行：

1. **WDDM 内核 GPU 引擎归属核实（`gdi32!D3DKMTQueryStatistics` + OBS 日志）**：
   - 持续编码期间 3 秒采样增量：
     - **UHD 770 (`LUID 0x15C6A`)**：`node1`（Video Encode 引擎）从 `1578.4 ms -> 3406.9 ms`（**`+1828.5 ms`**），`node0` 从 `295.2 ms -> 609.3 ms`。
     - **Arc B580 (`LUID 0x15823`)**：`node0`（3D 渲染）从 `2731.4 ms -> 3164.2 ms`（`+432.8 ms`），而 `node5`（Video Encode）保持 **`0.3 ms -> 0.3 ms`（`+0.0 ms`）**。
   - OBS 日志确认绑定 `Intel(R) UHD Graphics 770`、`API=2.15`、`platformDeviceId=0xa780`、`D3D11 LUID=0x15c6a`、`LowPower=ON (VDENC)`、`VUI(full=0,cp=1,tc=1,mc=1)`；单次编码器初始化耗时 ~**28 ms**（对比官方 `obs-qsv11` 约 1350 ms），单帧 `encode()` 中位数耗时 **2.20 ms**（P99 **4.21 ms**）。
2. **录制与回放分离 + 共享编码器并发（均经 `ffprobe` + `ffmpeg -v error -xerror` 校验）**：
   - 独立录制（`mp4_output` Hybrid MP4）：`265` 视频包、`4` 音轨、封装时长 `4.417s / 4.395s`、首帧 IDR `K__`、DTS 单调、0 解码错。
   - 独立回放（`replay_buffer` / `obs-ffmpeg-mux`）：`236` 视频包、`4` 音轨、封装时长 `3.933s / 3.925s`、首帧 IDR `K__`、DTS 单调、0 解码错。
   - 共享编码器并发（录制 + 回放共用 `obs_qsv_ma_hevc`）：录制中途停止（`144` 视频包、`2.400s / 2.368s`）后，回放保持活动并继续保存（`656` 视频包、`10.933s / 10.923s`），两份成片均 4 音轨、0 解码错。
   - > **验证口径说明**：上述自动化检验的是音视频轨封装时长一致性（`|v_dur - a_dur| < 1.0s`）、DTS 单调性、PTS 无重复及全量软件解码零错，**并非**基于闪烁/蜂鸣测试源的感知级音画内容同步测量。
3. **15 秒受控 1440p60 持续负载（P1 烟雾验证）**：
   - `895` 视频包（`14.917s / 14.891s`，4 音轨，0 解码错），**`outputSkippedFrames = 0`**、**`renderSkippedFrames = 0`**、`activeFps = 60.00`；OBS 退出码 `0`。
   - > **验证口径说明**：15 秒静态测试源持续录制仅作为 P1 编码管线功能与基础吞吐烟雾检查；长时真实游戏场景下的帧时间/性能评测留待 P3。

---

## 5. B1 纯净对照组内核句柄归因与 52 轮复测 [实测事实 + 上游源码证实]

### 5.1 为什么必须做纯净对照归因

前期观察到 52 轮 OBS 回放启停中，无论使用 `obs_x264` 还是修复内部 flush 后的 `obs_qsv_ma_hevc`，进程总句柄均以约 `+1.8 ~ +2.0 handles/cycle` 增长。为严谨区分“上游 OBS 33.0.3 自身基线”、“`obs-websocket` 自动化链路”与“本插件贡献”，我们额外解压一份**从未部署过任何第三方插件或 Lua 脚本的纯净官方 OBS 33.0.3 Portable**（`_sandbox/obs-clean/`，仅含官方自带 22 个模块），并编写只读每进程句柄类型采集工具（`tests/integration/handle_diff_tool.cpp`，调用 `NtQueryInformationProcess(ProcessHandleInformation=51)` + `NtQueryObject(ObjectTypeInformation)`）及纯 `libobs` 最小复现程序，完成全维度对照。

### 5.2 分组归因对照矩阵（含已加载模块与内核对象类型差值）

| 组别 | 测试环境与已加载模块 | 编码器 / 操作模式 | 暖机后句柄变化 (`c5 -> end`) | 停后 `+15s` 静置 | 句柄斜率 | 内核对象类型差值 (`c5 -> end` / `+15s`) | 存活线程变化 |
|---|---|---|---|---|---|---|---|
| **Group A（纯 `libobs` 零 WebSocket / 零插件）** | 仅 `obs.dll` + `obs-x264.dll` + `obs-ffmpeg.dll`（无 `obs-websocket.dll`、无 Qt、无本插件） | `obs_x264` / `replay_buffer` `start_stop_only`（15 轮） | `453 -> 473` (`+20`, 10 轮) | — | **`+2.00/轮`** | **`Event: +10, Thread: +10`**（其余全部对象类型 **`0`**） | 稳定 |
| **Group B1（纯净官方 OBS，无本插件）** | `_sandbox/obs-clean/`（22 个官方内置模块，零本插件、零 Lua） | `obs_x264` / `start_stop_only`（15 轮） | `1851 -> 1871` (`+20`) | `1865` (`+14`) | **`+2.00/轮`** | `Event: +10, Thread: +10`（+15s: `Event:+8, Thread:+8, IoCompletion:-2`） | `45 -> 40` |
| **Group B2（纯净官方 OBS，仅保存不重启）** | `_sandbox/obs-clean/`（22 个官方内置模块，零本插件） | `obs_x264` / `save_only`（15 次 `SaveReplayBuffer`，不停止回放） | `1880 -> 1880` (`+0`) | `1880` (`+0`) | **`+0.00/轮`** | **`{}`（完全 0 变化）** | 稳定 |
| **Group B3（纯净官方 OBS，保存+重启）** | `_sandbox/obs-clean/`（22 个官方内置模块，零本插件） | `obs_x264` / `save_restart`（12 轮） | `1872 -> 1882` (`+10`, 8 轮) | `1882` (`+10`) | `+1.25/轮` | `Event: +6, Thread: +6, IoCompletion: -2` | 稳定 |
| **Group C（加载本插件但仍用 `obs_x264`）** | `_sandbox/obs-portable/`（22 个官方模块 + `obs-qsv-multiadapter.dll`） | `obs_x264` / `start_stop_only`（15 轮） | `1889 -> 1909` (`+20`) | `1903` (`+14`) | **`+2.00/轮`** | `Event: +10, Thread: +10`（与 Group B1 逐项完全相同，加载本插件与 `mfxLoader` 增量 **`+0.00`**） | 稳定 |
| **Group D1（纯净官方 OBS + 官方 `obs-qsv11`）** | `_sandbox/obs-clean/`（零本插件） | 官方 `obs_qsv11_hevc`（Arc B580）/ `start_stop_only`（15 轮） | `2264 -> 3049` (**`+785`**) | `3049`（零回收） | **`+78.50/轮`** | `Event:+508, Thread:+208, IoCompletion:+48, TypeIdx_56:+20, Section:+1` | **`66 -> 341`**（持续暴涨） |
| **Group D2（本插件 `obs_qsv_ma_hevc`）** | `_sandbox/obs-portable/`（22 个官方模块 + `obs-qsv-multiadapter.dll`） | `obs_qsv_ma_hevc`（UHD 770）/ `start_stop_only`（15 轮） | `1891 -> 1905` (`+14`) | `1905` (`+14`) | `+1.40/轮` | `Event: +8, Thread: +8, IoCompletion: -2`（与 Group B1 `+15s` 完全一致） | 稳定 |

> 注：纯净组 `_sandbox/obs-clean/` 实际加载的 22 个官方模块（见 OBS 日志 `Loaded Modules:`）为：`win-wasapi.dll`, `win-dshow.dll`, `win-capture.dll`, `vlc-video.dll`, `text-freetype2.dll`, `rtmp-services.dll`, `obs-x264.dll`, `obs-websocket.dll`, `obs-webrtc.dll`, `obs-vst.dll`, `obs-transitions.dll`, `obs-text.dll`, `obs-qsv11.dll`, `obs-outputs.dll`, `obs-filters.dll`, `obs-ffmpeg.dll`, `obs-browser.dll`, `nv-filters.dll`, `image-source.dll`, `frontend-tools.dll`, `decklink-output-ui.dll`, `decklink-captions.dll`, `coreaudio-encoder.dll`（其中测试组 `_sandbox/obs-portable/` 仅比纯净组多 `obs-qsv-multiadapter.dll` 1 个模块；而 Group A 纯 `libobs` 进一步排除了 `obs-websocket.dll` 与 Qt 前端）。

### 5.3 上游 OBS 33.0.3 源码精确根因定位 [源码实证]

对照 OBS Studio `33.0.3`（`f2aa9ce69`）源码 `libobs/obs-output.c`：
- `obs_output_end_data_capture_internal` 启动 `end_data_capture_thread` 并将 `output->end_data_capture_thread_active` 设为 `true`（`libobs/obs-output.c:2907-2911`）。
- 线程函数 `end_data_capture_thread` 在退出前主动执行 `os_atomic_set_bool(&output->end_data_capture_thread_active, false)`（`libobs/obs-output.c:2870`），但**未调用 `pthread_detach`**。
- 后续输出重启与销毁处的清理守卫 `if (data_capture_ending(output)) pthread_join(output->end_data_capture_thread, NULL)`（`libobs/obs-output.c:302, 2574, 2907`）均因该标志已为 `false` 而跳过 `pthread_join`。
- 在 Windows `w32-pthreads` 下，每个未 `join`/未 `detach` 的已结束线程固定残留 **1 个已终止 `Thread` 句柄 + 1 个内部 `Event` 句柄 = 精确 `+2 handles`**。这完美解释了为何 Group A（纯 `libobs`）、Group B1（纯净官方 OBS）每轮精确增加 `Event: +1, Thread: +1`、存活线程数不涨，且不停止输出的 Group B2（`SaveReplayBuffer` only）严格为 **`+0 handles`**。

### 5.4 52 轮同条件纯净对照压测与独立复测 (`run_portable_obs_suite.py --mode b1-soak50`) — **2/2 PASS**

对“纯净官方 OBS 33.0.3 (`_sandbox/obs-clean/`, 零本插件, `obs_x264`)”与“本插件 `obs_qsv_ma_hevc` (`_sandbox/obs-portable/`, UHD 770, `ICQ=28`)”执行完整 52 轮启停 + 每 10 轮保存 MP4 + 停后 `+5s`/`+15s` 静置观测，并**独立复测一次**：

| 轮次 | 对照组 | 暖机 `c5` | 结束 `c52` | `+5s` 静置 | **`+15s` 静置** | `+15s` 净增量（47 轮） | `+15s` 内核对象类型差值 | 存活线程 | 私有内存 (`c5->c52`) | 退出码 |
|---|---|---|---|---|---|---|---|---|---|---|
| **Run #1** | 纯净官方 OBS (`obs_x264`, 零插件) | `1876` | `1955` | `1955` | **`1955`** | `+79` (`+1.68/轮`) | `ALPC:-4, Event:+43, IoComp:-3, Thread:+44, Timer:-1` | `46 -> 39` | `230.5 -> 231.5 MB` | `0` |
| **Run #1** | 本插件 `obs_qsv_ma_hevc` (UHD 770) | `1891` | `1979` | `1979` | **`1969`** | **`+78` (`+1.66/轮`)** | **`ALPC:-4, Event:+42, IoComp:-3, Thread:+44, Timer:-1`** | `46 -> 42` | `407.0 -> 402.2 MB` | `0` |
| **Run #2（复测）** | 纯净官方 OBS (`obs_x264`, 零插件) | `1874` | `1953` | `1953` | **`1953`** | `+79` (`+1.68/轮`) | `ALPC:-4, Event:+43, IoComp:-3, Thread:+44, Timer:-1` | `46 -> 39` | `228.7 -> 228.7 MB` | `0` |
| **Run #2（复测）** | 本插件 `obs_qsv_ma_hevc` (UHD 770) | `1891` | `1979` | `1979` | **`1969`** | **`+78` (`+1.66/轮`)** | **`ALPC:-4, Event:+42, IoComp:-3, Thread:+44, Timer:-1`** | `46 -> 41` | `429.4 -> 412.5 MB` | `0` |

> **关键结论**：
> 1. 两次独立 52 轮实验呈现**逐句柄级完全可复现性**：停后 `+15s`（Windows 线程池空闲回收后），本插件 UHD 770 的净增量在两轮中均为 `+78`（`+1.66/轮`），比同条件纯净官方 OBS 33.0.3（`+79`，`+1.68/轮`）还少 1 个句柄，对象类型差值完全重合（仅来自上游 `libobs/obs-output.c:2870` 的 `+44 Thread` + `+42~43 Event`）。
> 2. 两次 52 轮期间在 `c1/c10/c20/c30/c40/c50/c52` 保存的全部 14 份（每轮 7 份）回放 `.mp4` 均通过 `ffprobe` + `ffmpeg -v error -xerror` 校验（4 音轨、首帧 IDR `K__`、DTS 单调、0 解码错）。
> 3. 因此，**整个 OBS 33.0.3 进程基线因上游 `end_data_capture_thread` 并非平稳（`+2/轮`），而本插件自身相对纯净官方 OBS 的增量句柄为严格 `0.00/轮`**（同时独立后端 25 轮双卡 `NO-DRAIN`/`WITH-DRAIN` 与 20 轮 partial-Init 句柄增量均为严格 `0`，远优于官方 `obs_qsv11_hevc` 在本机实测的 `+78.50 handles/cycle` 与线程暴涨）。本项目遵循不修补上游 `libobs` 的范围边界，已在 OpenSpec 验收说明中如实区分上游 OBS 基线与插件零增量。
