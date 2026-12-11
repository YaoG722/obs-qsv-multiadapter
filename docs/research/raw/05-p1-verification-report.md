# 05. P1 实现与全链路隔离验证报告

> **验证日期**：2026-12-10（UTC+8，含 P1 复审局部收尾验证）  
> **硬件与软件基线**：Windows 11 26H2 (`10.0.26300`)、Intel Core i5-14600K（UHD Graphics 770 驱动 `32.0.101.7095` / VPL API 2.15）+ Intel Arc B580（驱动 `32.0.101.9175` / VPL API 2.17，**HAGS 开启**）、OBS Studio `33.0.3` Portable（纯净版 `_sandbox/obs-clean/` 与插件测试版 `_sandbox/obs-portable/`，上游 commit `f2aa9ce69`）、`intel/libvpl` 静态链接（固定 commit `ec718e8ede859f16d29c3cdeba3a3025031bc83d`）、FFmpeg/ffprobe 独立软件解码校验。  
> **隔离状态**：全程运行在工作区 `_sandbox/` 内，未修改宿主 OBS 安装目录、日常用户配置、系统驱动或 HAGS 设置；测试 runner 在运行时强制校验全部路径位于 `_sandbox/` 内、仅允许清理带专用标记的输出目录，并使用动态空闲端口 + 随机临时 WebSocket 密码（退出自动关闭服务）。  
> **可复现测试资产**：见 `tests/unit_tests.cpp`、`tests/hw_matrix_tests.cpp`、`tests/integration/`（`obs_host_test.cpp`、`handle_diff_tool.cpp`、`run_portable_obs_suite.py` 及 `tests/integration/README.md`）。

---

## 1. 构建与二进制边界检查 [实测事实]

- **构建工具链**：Visual Studio 18 MSVC `19.52.37032.0` + CMake `4.3.1` + Ninja（Release x64，`/W4 /EHsc /utf-8`，本项目 `src/` 与 `tests/` 源码 **0 警告**）。
- **CMake 依赖门禁**：默认 `OBS_QSV_MA_BACKEND_ONLY=OFF` 强制要求构建 `obs-qsv-multiadapter.dll`（缺失 OBS 33 头文件或 `obs.lib` 时直接 `FATAL_ERROR`，仅在显式指定 `-DOBS_QSV_MA_BACKEND_ONLY=ON` 时允许跳过 DLL）。
- **DLL 导出表**（`dumpbin /exports obs-qsv-multiadapter.dll`）：仅导出标准 OBS 33 模块入口 9 个符号（`obs_module_load`, `obs_module_unload`, `obs_module_ver`, `obs_module_set_pointer`, `obs_module_name`, `obs_module_description`, `obs_module_set_locale`, `obs_module_get_string`, `obs_module_free_locale`）。
- **DLL 依赖表**（`dumpbin /dependents obs-qsv-multiadapter.dll`）：仅动态依赖 `obs.dll`、Windows 系统库（`d3d11.dll`, `dxgi.dll`, `ADVAPI32.dll`, `KERNEL32.dll`, `ole32.dll`）及标准 MSVC/UCRT；静态链接 `libvpl`，无任何外部 `libvpl.dll` 或 `w32-pthreads.dll` 依赖。
- **异常安全边界**：`VplEncoder::Close()`、`~VplEncoder()`、`MarkFatalFromCallback()`、`VplRuntime::NotifySessionClosed()`/`Shutdown()` 均声明 `noexcept`；全部 OBS C-ABI 回调外层统一包裹 `try/catch` 与非分配日志兜底，且 `HevcEncode` 捕获异常时会标记后端 fatal 使后续 `destroy()` 跳过正常 flush 直接安全清理。
- **插件包结构**：`_sandbox/obs-portable/plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll` + `data/locale/{en-US,zh-CN}.ini`，Portable OBS 33.0.3 启动直接加载并正确显示中文本地化名称 `QuickSync HEVC (多适配器)`。

---

## 2. 单元测试与双卡后端矩阵验证 [实测事实]

### 2.1 纯单元测试 (`qsv_ma_unit_tests.exe`) — **PASS**

覆盖以下全部核心契约（不依赖 GPU 驱动）：
- **持久化键、NV12 维度校验与对齐区边缘填充**：持久化硬件键格式化与合法性解析；`ValidateNv12Dimensions` 拒绝奇数/过小/溢出尺寸；`CopyNv12WithAlignedEdgePadding` 验证非 16 对齐尺寸（如 `1600x900`）仅复制对齐范围内 crop 外边缘像素（Y 复制末列/末行，UV 复制末 `(U,V)` 对/末行，不触碰 `alignedW` 之外内存，2560x1440 零额外开销）。
- **三层确定性设备解析与非合并去重**：Tier 1 精确匹配、Tier 1 精确物理卡存在但不支持目标 Codec 时立即报错、Tier 2 唯一物理型号 PCI 漂移重匹配并产出 `WARNING`、同物理 LUID 多 VPL 实现择优单选（不跨 `implIdx` 做 OR 能力合并）、同型号多物理卡一律按歧义拒绝、设备缺失拒绝不静默换卡。
- **首次无配置预选、90 kHz 时间戳、缓冲扩容与 AUD 安全 IDR 注入**：覆盖 B580/UHD/未初始化回退、`59.94 fps` 5000 帧无损往返与 B 帧负初始 DTS、`frame_rate_divisor=2`、`119.88 fps`、`BufferSizeInKB * 1000 * max(1, BRCParamMultiplier)` 扩容上限，以及 IDR 逐项补齐缺失 `VPS`/`SPS`/`PPS`。
- **异步状态机、`syncp` 所有权与 `Close()` 罕见错误路径（`VplOps` 桩件）**：
  - `MFX_WRN_DEVICE_BUSY` 已知在途 `syncp` 按 FIFO 排空 `0..pos` 维持解码序；未知外部 `syncp` 仅作等待屏障（不绑定空闲槽、不产出包、不刷新无进展预算，持续未知 `BUSY` 超时退出）；
  - `MFX_WRN_IN_EXECUTION` 保持槽位 `inFlight` 且不重置计时；严格拒绝 `MFX_ERR_NONE && syncp == nullptr` 与 `SyncOperation == MFX_ERR_NONE && DataLength == 0`；
  - `Close()` 在 `BUSY` 已知槽同步返回致命错误（如 `MFX_ERR_DEVICE_FAILED`）后立即中止整个 flush 循环并跳过尾部同步循环，直接进入 `MFXVideoENCODE_Close` -> `MFXClose`（不二次提交 `NULL`、不重复同步）；
  - `MarkFatalFromCallback()` 标记后 `Close()` 跳过正常 flush。

### 2.2 双卡物理发现、`NO-DRAIN` 压测与 Arc B580 80 轮分段内存核实 (`qsv_ma_hw_tests.exe`) — **PASS**

- **适配器发现（Task 2.3）**：仅返回 2 张去重物理 Intel GPU：
  - `Intel(R) UHD Graphics 770 (iGPU, PCI 00:02.0)` — `pci:8086:a780:d0001458@0000:00:02.0`, `implIdx=1`, `API=2.15`, `HEVC=Y AVC=Y AV1=N`
  - `Intel(R) Arc(TM) B580 Graphics (dGPU, PCI 03:00.0)` — `pci:8086:e20b:21151ef7@0000:03:00.0`, `implIdx=0`, `API=2.17`, `HEVC=Y AVC=Y AV1=Y`
  - 自动排除 `GameViewer Virtual Display Adapter` 同名 IDD 虚拟副本与 `Microsoft Basic Render Driver`；B580 渲染场景下默认预选 UHD 770。
- **双卡 25 轮 `NO-DRAIN`（OBS `destroy()` 真实停止路径）/`WITH-DRAIN` 与 20 轮部分初始化失败压测（Task 3.1 / B2）**：

| 压测项 | 轮次 | 停止路径 | 句柄变化 (`c5 -> end`) | 句柄增量 | `50ms` 瞬时私有内存差值 | `Close` 诊断与会话状态 |
|---|---|---|---|---|---|---|
| `UHD770_ICQ_B2_WithDrain` | 25 | `WITH-DRAIN` | `191 -> 191` | **`0`** | `+2 MB` | `Close=NONE`, `activeSessions=0` |
| `UHD770_ICQ_B2_NoDrain` | 25 | `NO-DRAIN`（OBS `destroy`） | `191 -> 191` | **`0`** | `-27 MB` | `Close=NONE`, `activeSessions=0` |
| `ArcB580_ICQ_B2_NoDrain` | 25 | `NO-DRAIN`（OBS `destroy`） | `191 -> 191` | **`0`** | `+60 MB`（见下方 80 轮等时静置核实） | `Close=NONE`, `activeSessions=0` |
| `ArcB580_CBR_LAFallback_NoDrain` | 25 | `NO-DRAIN`（含 LA 有界重试） | `191 -> 191` | **`0`** | `+1 MB` | `Close=NONE`, `activeSessions=0` |
| `PartialInit_Cleanup`（非法维度/不完整 Init） | 20 | 失败 RAII 清理 | `191 -> 191` (`c5->c20`) | **`0`** | 平稳 | 全部释放, `activeSessions=0` |

- **Arc B580 ICQ `NO-DRAIN` 独立进程 80 轮分段内存核实（`qsv_ma_hw_tests.exe --b580-mem-soak 80`）**：
  - 针对 25 轮短测中 `50ms` 瞬时采样观察到的 `+60 MB`，采用独立进程跑满 80 轮并对暖机点 `c5` 与终点 `c80` 执行**同等 `+5s`/`+15s` 静置**及每 10 轮中间采样：

| 采样点 | `50ms` 瞬时句柄 | `50ms` 瞬时私有内存 | `+5s` 静置私有内存 | `+15s` 静置句柄 / 私有内存 |
|---|---|---|---|---|
| **c5（暖机）** | `191` | `149 MB` | **`31 MB`**（延迟释放 ~118 MB） | `191` / **`31 MB`** |
| c10 / c20 / c30 / c40 / c50 | `191` | `152 / 153 / 151 / 151 / 151 MB` | — | — |
| c60 / c70 | `191` | `160 / 161 MB` | — | — |
| **c80（终点）** | `191` | `161 MB` | **`43 MB`**（延迟释放 ~118 MB） | `191` / **`43 MB`** |

  - **结论 [实测事实]**：Arc B580 驱动/堆在 `Close()` 后约 5 秒内会延迟回收约 `118 MB` 私有内存；此前 25 轮 `+60 MB` 源于 `50ms` 瞬时采样落在了后台回收窗口前后。延长至 80 轮（75 轮有效计数）后，`50ms` 瞬时值在 `149–161 MB` 平台内保持平稳，等时 `+15s` 静置值为 `31 -> 43 MB`（`+12 MB` / 75 轮，即有限缓存，无持续线性增长），全程句柄严格 `191 -> 191 (delta = 0)`（注：`activeSessions=0` 仅作为内部计数核对，资源释放结论以进程句柄/静置内存与 `MFXVideoENCODE_Close`/`MFXClose == MFX_ERR_NONE` 共同佐证）。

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
| `uhd_post_fatal_restart`（模拟故障态） | UHD 770 | 注入故障态 `Close()` 耗时 **12 ms** (`normalFlushAttempted=0`) 后重启 | 跳过二次 60s 等待并干净重启编码（状态机模拟故障，非真实 GPU 挂死） | 20 / 1 | `1280x720`, 20 帧, 0 错 |

---

## 3. 真实 `libobs` 33.0.3 宿主集成与共存验证 (`qsv_ma_obs_host_test.exe`, `Task 4.2` / `4.3`) — **PASS**

在 `_sandbox/obs-portable/bin/64bit/` 下直接加载真实 `libobs-d3d11.dll`（Arc B580 渲染、HAGS 开启）、官方 `obs-qsv11.dll` 与本插件 `obs-qsv-multiadapter.dll` 执行 6 项集成测试（全部实测通过）：
1. **GPU 持久化与失效键保护（B3）**：首次未保存配置经 `obs_properties_apply_settings` 后，自动将 `adapter_id` 具象化为用户值 `pci:8086:a780:d0001458@0000:00:02.0`；已保存不可用键 `pci:8086:dead:12345678@0000:09:00.0` 在 UI 下拉中保留为 `[Unavailable]` / `[不可用]` 且不被回调改写，启动时返回失败并通过 `obs_encoder_set_last_error()` 输出清晰报错，绝不静默换卡。
2. **同进程官方 `obs_qsv11_hevc` + `obs_qsv_ma_hevc` 并发双路编码（Q3）**：同时在 `2560x1440@60` 运行 2.5s，`obs_qsv_ma_hevc`（UHD 770）产出 `143` 包（`2` IDR, `dtsMono=1`, `lastPTS=144`），官方 `obs_qsv11_hevc`（B580）产出 `147` 包（`2` IDR, `dtsMono=1`, `lastPTS=146`），双方独立关闭且 `obs_shutdown()` 干净卸载。
3. **共享编码器并发（S3）**：双输出共享同一 `obs_qsv_ma_hevc`，先停止输出 A（`52` 包），输出 B 持续从 `52` 包平滑增长至 `112` 包且 `dtsMono=1`。
4. **真实 `obs_encoder_set_frame_rate_divisor(enc, 2)` 实测（Q2）**：在真实 60 fps `libobs` 管线下设置 `frame_rate_divisor=2`，协商日志确认 `2560x1440 @60/2, divisor=2`、`1.5s` 输出 `39` 包、`allEvenPts=1`、`dtsMono=1`。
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
3. **15 秒受控静态源 1440p60 持续负载（P1 烟雾验证）**：
   - `895` 视频包（`14.917s / 14.891s`，4 音轨，0 解码错），**`outputSkippedFrames = 0`**、**`renderSkippedFrames = 0`**、`activeFps = 60.00`；OBS 退出码 `0`。
   - > **验证口径说明**：15 秒静态测试源持续录制仅作为 P1 编码管线功能与基础吞吐烟雾检查；长时真实游戏场景下的帧时间/性能评测留待 P3。

---

## 5. B1 纯净对照组内核句柄归因与 52 轮复测 [实测事实 + 上游源码证实]

### 5.1 归因对照矩阵（含手动 GUI 零 WebSocket、纯 `libobs` 与原生 QSV 正常间隔复测）

使用全新解压、从未部署本插件或任何第三方脚本的官方 OBS 33.0.3（`_sandbox/obs-clean/`，仅官方自带 22 个内置模块）、已入库的纯 `libobs` 归因模式（`qsv_ma_obs_host_test.exe --pure-libobs-attribution 15`）及只读每进程句柄对象类型检查工具（`qsv_ma_handle_diff.exe`，调用 `NtQueryInformationProcess(ProcessHandleInformation=51)` + `NtQueryObject(ObjectTypeInformation)`）完成全维度对照：

| 组别 | 测试环境与已加载模块 | 编码器 / 操作模式 | 句柄变化 | 停后 `+15s` 静置 | 句柄斜率 | 内核对象类型差值 | 存活线程变化 |
|---|---|---|---|---|---|---|---|
| **Group A1（纯净官方 GUI，人工手动点击，WebSocket 关闭）** | `_sandbox/obs-clean/`（22 官方模块，**`obs-websocket` 服务关闭**，零本插件、零脚本） | `obs_x264` / 人工点击「启动/停止回放缓存」连续 8 轮（两次独立手动测试） | 测 1（前 4 轮）:`1802->1804->1806->1808`（每轮 `+2`）；测 2（第 3–8 轮线程池稳定后）:`1840->1842->1844->1846->1848->1850`（连续 5 次精确 `+2`） | `h_rest5=1850`（与前序 `+2/轮` 连续） | **`+2.00/轮`**（稳态段） | `c2->c7`: `Event:+3, Thread:+3, IoCompletion:-2`（含启动期 5 个工作线程退出后净增 `+1 Event + +1 Thread`/次） | 稳定（`34` / `37`） |
| **Group A2（纯 `libobs` 零 WebSocket / 零 Qt / 零插件）** | `qsv_ma_obs_host_test.exe --pure-libobs-attribution 15`（仅 `obs.dll + obs-x264.dll + obs-ffmpeg.dll`） | `obs_x264` / `replay_buffer` `start_stop_only`（15 轮） | `c5=448 -> c15=468`（`+20`, 10 轮，每轮精确 `+2`） | — | **`+2.00/轮`** | **`Event: +10, Thread: +10`**（其余全部对象类型 `0`） | 稳定 |
| **Group B1（纯净官方 OBS，无本插件）** | `_sandbox/obs-clean/`（22 官方模块，零本插件） | `obs_x264` / `start_stop_only`（15 轮） | `1851 -> 1871` (`+20`) | `1865` (`+14`) | `+2.00/轮` | `Event:+10, Thread:+10`（+15s: `Event:+8, Thread:+8, IoCompletion:-2`） | `45 -> 40` |
| **Group B2（纯净官方 OBS，仅保存不重启）** | `_sandbox/obs-clean/`（22 官方模块，零本插件） | `obs_x264` / `save_only`（15 次 `SaveReplayBuffer`，不停止回放） | `1880 -> 1880` (`+0`) | `1880` (`+0`) | **`+0.00/轮`** | `{}`（完全 0 变化） | 稳定 |
| **Group C（加载本插件但仍用 `obs_x264`）** | `_sandbox/obs-portable/`（22 官方模块 + `obs-qsv-multiadapter.dll`） | `obs_x264` / `start_stop_only`（15 轮） | `1889 -> 1909` (`+20`) | `1903` (`+14`) | `+2.00/轮` | `Event:+10, Thread:+10`（相对 B1 未检测到额外增长） | 稳定 |
| **Group D1a（纯净官方 OBS + 原生 `obs_qsv11_hevc`，正常间隔复测）** | `_sandbox/obs-clean/`（零本插件，`--mode qsv11-normal`） | 官方 `obs_qsv11_hevc`（Arc B580）/ **`2.5s` 运行 + 等待完全停止 + `2.0s` 间隔**（8 轮，`c2->c8` 共 6 轮） | `2029 -> 2497` (**`+468`**) | `2487` (**`+458`**，几乎无回收) | **`+76.33/轮`**（+15s） | `Event:+301, Thread:+123, IoCompletion:+27, TypeIdx_56:+12` | **`86 -> 201 -> +15s:200`**（约 `+19` 存活线程/轮；内存 `279.6 -> 392.2 MB`） |
| **Group D2（本插件 `obs_qsv_ma_hevc`）** | `_sandbox/obs-portable/`（22 官方模块 + `obs-qsv-multiadapter.dll`） | `obs_qsv_ma_hevc`（UHD 770）/ `start_stop_only`（15 轮） | `1891 -> 1905` (`+14`) | `1905` (`+14`) | `+1.40/轮` | `Event:+8, Thread:+8, IoCompletion:-2` | 稳定 |

> **说明**：
> - Group A1 手动点击实验直接验证了“用户正常使用原版官方 OBS（无 `obs-websocket` 服务、无第三方插件、无脚本）手动点击启停回放缓存”同样出现每次停止 `+2` 句柄的残留（`obs-websocket` 仅加载模块、日志确认 `WebSocketServer::Start` 从未执行）。
> - Group D1a 正常间隔复测证实：本机纯净官方 OBS `33.0.3` 搭配原生 `obs_qsv11_hevc`（Arc B580 驱动 `32.0.101.9175`）在 2.5s 运行 + 2.0s 停止间隔及停后 +15s 静置下，依然稳定复现 `+76.33 handles/cycle`、存活线程 `86 -> 200` 与私有内存 `279.6 -> 392.2 MB` 的显著增长，并非 0.3s 快速启停伪影。本报告仅将其作为本机实测对比现象记录，不凭句柄类型计数推断单一底层 VPL 泄漏机制，亦不修改原生日常 OBS。

### 5.2 上游 OBS 33.0.3 源码根因定位 [源码实证]

对照 OBS Studio `33.0.3`（`f2aa9ce69`）源码 `libobs/obs-output.c:2834-2923`：
- `end_data_capture_thread` 退出前执行 `os_atomic_set_bool(&output->end_data_capture_thread_active, false)`（L2870），且线程创建后未调用 `pthread_detach`。
- 启动/销毁处的清理守卫 `if (data_capture_ending(output)) pthread_join(output->end_data_capture_thread, NULL)`（L302, L2574, L2907）因此跳过 `pthread_join`。
- 在 Windows `w32-pthreads` 下，每个未 `join`/未 `detach` 的已结束线程固定残留 1 个已终止 `Thread` 句柄 + 1 个内部 `Event` 句柄 = `+2 handles`，与 Group A1（手动 GUI）、Group A2（纯 `libobs`）、Group B1（+2/轮，存活线程不涨）及 Group B2（仅保存不停止 +0）完全吻合。

### 5.3 52 轮同条件纯净对照压测与独立复测 (`run_portable_obs_suite.py --mode b1-soak50`) — **2/2 PASS**

对“纯净官方 OBS 33.0.3 (`_sandbox/obs-clean/`, 零本插件, `obs_x264`)”与“本插件 `obs_qsv_ma_hevc` (`_sandbox/obs-portable/`, UHD 770, `ICQ=28`)”执行完整 52 轮启停 + 每 10 轮保存 MP4 + 等时停后 `+5s`/`+15s` 静置观测，并独立复测一次（主验收以等时 `+15s` 静置对照、对象类型差值及独立后端结果为准）：

| 轮次 | 对照组 | 暖机 `c5` | 结束 `c52` | `+5s` 静置 | **`+15s` 静置** | `+15s` 净增量（47 轮） | `+15s` 内核对象类型差值 | 存活线程 | 私有内存 (`c5->c52`) | 退出码 |
|---|---|---|---|---|---|---|---|---|---|---|
| **Run #1** | 纯净官方 OBS (`obs_x264`, 零插件) | `1876` | `1955` | `1955` | **`1955`** | `+79` (`+1.68/轮`) | `ALPC:-4, Event:+43, IoComp:-3, Thread:+44, Timer:-1` | `46 -> 39` | `230.5 -> 231.5 MB` | `0` |
| **Run #1** | 本插件 `obs_qsv_ma_hevc` (UHD 770) | `1891` | `1979` | `1979` | **`1969`** | **`+78` (`+1.66/轮`)** | `ALPC:-4, Event:+42, IoComp:-3, Thread:+44, Timer:-1` | `46 -> 42` | `407.0 -> 402.2 MB` | `0` |
| **Run #2（复测）** | 纯净官方 OBS (`obs_x264`, 零插件) | `1874` | `1953` | `1953` | **`1953`** | `+79` (`+1.68/轮`) | `ALPC:-4, Event:+43, IoComp:-3, Thread:+44, Timer:-1` | `46 -> 39` | `228.7 -> 228.7 MB` | `0` |
| **Run #2（复测）** | 本插件 `obs_qsv_ma_hevc` (UHD 770) | `1891` | `1979` | `1979` | **`1969`** | **`+78` (`+1.66/轮`)** | `ALPC:-4, Event:+42, IoComp:-3, Thread:+44, Timer:-1` | `46 -> 41` | `429.4 -> 412.5 MB` | `0` |

> **关键结论**：
> 1. 两次独立 52 轮实验在停后等时 `+15s` 静置下均为 `+79`（纯净官方 OBS） vs `+78`（本插件 UHD 770），对象类型增长模式一致（仅相差 1 个 `Event`，无其他对象类型新增），存活线程平稳、静置私有内存略降，全部 14 份（每轮 7 份）回放 `.mp4` 均通过 `ffprobe` + `ffmpeg -v error -xerror` 校验。
> 2. 结合独立后端双卡 25 轮 `NO-DRAIN`/`WITH-DRAIN`、20 轮 partial-Init 及 Arc B580 80 轮等时静置压测（全部 `handle_delta = 0`、无持续线性内存增长），在当前测试条件下**未检测到本插件引入持续性额外句柄、线程或私有内存残留**。本项目不修补上游 `libobs`，已在 OpenSpec 验收说明中如实区分上游 OBS 33.0.3 基线与本插件自身增量。

## 6. 独立复核与修订依据

审查基准 `4535eee53908fe99241cce2a9d7a7625dcf451f4`。源码核查发现有符号码率先缩窄再计算乘数，异常设置可能导致除零；OBS 33.0.3 定义的 V210/R10L 也会绕过原先的高位深拒绝分支。修订采用生效字段校验和明确的 SDR 格式范围。既有资源统计只代表本机采样窗口内的增量。

**实测。** 固定通用 loader 筛选、按 LUID 创建设备、启用 D3D 多线程保护，成功 SetHandle 后，在两张卡上各做三次 GetHandle。每次均返回所传设备指针，成对 AddRef/Release 诊断读数在 UHD 770 (32.0.101.7095) 与 B580 (32.0.101.9175) 都为 4→4、4→4、4→4。以根 CMake 配置构建目标 `qsv_ma_handle_probe`，在独立短生命周期进程运行。探针不推断返回指针的所有权，进程退出后回收其资源。[探针](../../../experiments/vpl-probe/get_handle_probe.cpp)

**契约与推断。** 固定版本头文件规定回读 COM 接口增加引用并要求调用者释放。诊断读数支持本机按借用指针处理的解释，其他运行时行为仍未知。生产代码删除该回读，保留 loader 索引、实际 D3D11 LUID、SetHandle、QueryVersion/Platform 和真机执行归属验证。[Intel 头文件](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxvideo.h#L147-L164)

**后续验证。** 早期 feature_matrix 统计同步点但未全面检查同步结果和非空码流。ROI、Reset 等结果只作可行性线索，启用前需单独核对连续解码与实际效果。扩展第二种 codec 时再按 codec 选择同一 LUID 的实际实现索引。真实游戏帧时间及感知音画同步仍待 P2/P3。

### 6.1 本轮回归实测

实现提交 `d041097`，验证器提交 `5aa7513`。同一隔离 Release DLL 用于 libobs 宿主和 Portable OBS。实测条件沿用本报告开头的双卡、驱动、OBS 版本及 HAGS 配置。

| 检查 | 观察结果 |
|---|---|
| 配置与格式 | 单元测试分别注入 unknown PTS、unknown DTS，检查 fatal、无输出与错误原因。真实宿主检查 11 个数值组合，包括负值、超大值、无效的非生效字段及 65535/65536/200000 Kbps。后两种高码率用例分别协商出乘数 2、4。BGRA SDR 转换输出 40 包。P010、V210、R10L + 709 和 NV12 + PQ 四组各自被拒绝。 |
| 编码与关闭 | 两卡生成 15 份裸流（含两个 IDR 截断样本），均经独立软件解码。四组 25 轮后端启停 c5/c25 均为 197 个句柄。20 轮部分初始化失败后 c5/c20 为 197/197、activeSessions=0。模拟 fatal 关闭为 13 ms。80 轮观察及两次 52 轮对照沿用历史数据。 |
| GUI 持久化 | 新 Portable profile 起始使用 x264，编码设置 JSON 为空。通过真实 Qt 窗口选择多适配器 HEVC，保留 GPU 预选并在设置对话框点确定。磁盘出现 UHD 770 的具体 PCI 键。退出、重启后绑定日志匹配，保存 204 包 HEVC 与四轨 AAC。已按键指定 B580 的另一 profile 同样保存 204 包，均成功全轨解码并正常退出。 |
| 执行归属 | UHD 目标的三秒 WDDM 进程节点时间中，UHD node1 增加 1508.9 ms，Arc node5 持平；B580 目标下 Arc node1 增加 1774.8 ms，UHD 未采到活动节点。结合对应实际设备 LUID、平台、成功编码确认两卡切换。节点编号属于本次机器，单凭编号无法命名引擎。 |
| Portable E2E | Python 优化模式下，单独录制、单独回放、共享录制、停止录制后继续保存回放、15 秒持续录制分别有 265、243、152、663、895 个视频包，均通过逐轨时间戳、逐轨时长及全轨解码。15 秒样本 14.917 s / 四轨各约 14.891 s，编码输出跳帧计数为 0，渲染跳帧增量为 0（后者为单独观测，不属于编码跳帧门禁）。 |
| 验证工具 | 合并 HTTP 101 + Hello 的确定性测试、优化模式门禁和第四音轨缺时间戳/时长异常的负例均通过。强制采样失败判错，80 轮模式输出供分析的资源差值。 |

初次 GUI 重启验证直接在录制中关闭窗口，15 秒超时后测试工具终止了该 Portable 进程；这次退出不计作成功样本。随后在相同保存配置上先停止录制再退出，两张卡的正常退出码均为零。首次 adapter 预选通过 GUI 输出设置“保存”路径写入 profile，而非只因创建默认设置或开始编码就必然落盘。实际游戏、感知音画同步和长时压力仍属后续阶段。
收尾复核（基于原验收提交 932334f 的定向验证，验证器与文档修订随后单独提交）：

- 活动录制退出：插件与干净 OBS 33.0.3 x264 对照均在直接关闭时弹出原生“输出正在活动中”确认框。UI Automation 检出并点击“确定”后，插件约 0.54 秒退出，对照约 0.55 秒退出，均 exit code 0。插件日志显示 2505 帧、Hybrid MP4 完成封装 1ms、随后模块卸载。制品通过 ffprobe/ffmpeg 全轨检查，视频 41.75s，四条 AAC 约 41.707–41.728s。初次 15 秒超时由 CloseMainWindow 未处理确认框导致，测试工具的 kill 不能作为插件阻塞证据。观察过程和原始日志位于隔离目录 _sandbox/final-acceptance/。
- 旧 profile 空配置：将 recordEncoder.json 置为 {}，从 x264 profile 启动 Portable OBS 并开始录制。插件日志选择并绑定 UHD 770，记录成功，正常退出后 recordEncoder.json 仍为空。源码中 `get_defaults` 和无用户值属性回调提供临时默认预选，只有 OBS 设置保存路径调用 `WriteJsonData` 时才写入用户属性。既有非空无效键保留及失败路径此前另行覆盖。本次确认旧 profile 无键可运行且不会在未保存设置时静默产生持久选择。
- 验证器细化：此前 52 轮对照的 x264 产物未由媒体验证器检查，本次修复后对每组七个已保存 MP4 重跑 H.264/AAC、逐轨时间戳、逐轨时长、解码检查，要求成功才继续。最新 `python -B -O ... --mode e2e` 通过，视频包 265/243/152/663/895，均为 HEVC+4 AAC；持续录制 14.917s，outputSkippedFrames=0，outputTotalFrames=903，renderSkippedFramesDelta=0。
- 历史 52 轮对照媒体补核：两次实验中纯净 OBS 与插件各自保留的 7 个 Replay MP4，共 28 个文件全部通过相同的 H.264/HEVC、四轨 AAC、逐轨时间戳/时长及完整软件解码检查。结果逐文件打印于运行终端，原始媒体仍在各自隔离测试目录。
- OBS 33.0.3 上游语义：obs-websocket GetStats 暴露的 outputSkippedFrames 来自 `video_output_get_skipped_frames`，renderSkippedFrames 来自 `obs_get_lagged_frames`。两者不同线程/计数器，报告分别称编码输出跳帧与渲染跳帧。持续段起始时先停止其它输出，libobs 新视频消费者连接会重置 video-output 计数，因此断言本段结束计数器为零，同时要求 outputTotalFrames 非零。
- 初步架构观察：P1 模块 loader、每实例设备与 session、显存 surface ring 及异步同步边界有实证支撑，当前不建议大规模重写。每帧 map/copy、压缩包复制和 submit/drain/close 状态处理是后续 profiling/维护热点，尚无真实游戏负载数据支持优化。未来 codec/格式可评估共享设备枚举、绑定、所有权、队列/同步及媒体验证，独立维护 profile/色彩/位深/参数集和 codec 能力门禁。新增 codec 时再验证同一 LUID 的实现选择。

实际运行的 2026-12-11 收尾日志与媒体验证产物保留在 _sandbox/final-acceptance/，不纳入提交。
