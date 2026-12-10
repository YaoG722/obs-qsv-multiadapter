# 02. 技术生态、上游源码与第三方实现深度审计

> **审计日期**：2026-12-10（UTC+8）  
> **证据来源**：全部克隆至工作区 `_refs/` 的固定提交本地源码、Git 历史、GitHub API（PR/Issue/Release）以及本机 `obs-qsv11.dll` 二进制导入表。

---

## 1. 固定源码版本与上游动态 [客观事实]

| 仓库 | 本地路径 | 固定 Commit SHA | 锚点 Tag / 状态 | 最新代码活动 |
|---|---|---|---|---|
| `obsproject/obs-studio` | `_refs/obs-studio` | `f2aa9ce69caa7239ef26660b5889de4f53d9880e` | `33.0.3`（与本机一致） | 最新稳定版 `33.0.3` (2026-11-22)；预发布 `33.1.0-beta1` (2026-12-04) |
| `intel/libvpl` | `_refs/libvpl` | `ec718e8ede859f16d29c3cdeba3a3025031bc83d` | `v2.17.0` 之后 1 commit | 持续维护，API 2.17 |
| `obsproject/obs-plugintemplate` | `_refs/obs-plugintemplate` | `3e7d7ac3b5342cd7d9b88890b9c70b472d1520fc` | `buildspec.json` 仍指向 `31.1.1` | 需升级依赖版本以匹配 OBS 33 SDK |
| `ma3uk/obs-qsv-onevpl` | `_refs/obs-qsv-onevpl` | `c934c44cbf584605a724e033f57dc91fbfa29790` | `1.2.0.8_dev` | 2025-07-17 宣布暂停开发，最后代码提交 2025-01-04 |
| `HEIHUAa/obs-qsv-onevpl-boost` | `_refs/obs-qsv-onevpl-boost` | `df720ee2b1cb2449d661bad8ffd60dc7347b64e2` | `v0.2.0` | 2026-10-03 Major update（单文件膨胀至近 7000 行） |
| `wymxedq/obs-qsv-lowpower` | `_refs/obs-qsv-lowpower` | `59f9b96ea2514604f0b85d6b9805ca3c0fbe232c` | `v0.1.0` | 2026-11-08，基于 OBS 33.0.1 的实验性独立插件 |

### OBS 33.0.3 -> 33.1.0-beta1 / `master` 上游差异 [客观事实]

- `33.0.3...33.1.0-beta1` 在 `plugins/obs-qsv11/`、`libobs/obs-encoder.*`、`plugins/obs-nvenc/` 中 **0 文件变更**。
- `33.0.3..origin/master` 在 `plugins/obs-qsv11/` 仅有 1 条无关构建提交（`9d51b3ecf`: Windows exe 文件描述符）。
- **上游未合并关键 PR 与 Issue**：
  - **PR #13771**（Open，2026-09-13，`obs-qsv11: Close MFX session and unload loader`）与 **Issue #13803**（Open，2026-10-14）：明确指出官方 Windows `obs-qsv11` 每次停止录制都会泄漏 `mfxLoader` 和 `mfxSession`（与长期回放重启直接相关）。
  - **PR #13152**（Open，2026-12-10）：NVENC & QSV RGB/YUV444 纹理编码，不涉及多适配器选择。
  - **上游目前无任何 PR 在 `obs-qsv11` 中实现用户级独立 Intel GPU 选择**。

---

## 2. OBS 33.0.3 官方 `obs-qsv11` 逐行代码审计 [客观事实]

### 2.1 实际调用链与二进制依赖

```text
obs_module_load() [obs-qsv11-plugin-main.c:76]
  -> check_adapters() [common_utils_windows.cpp:161]
     -> enum_graphics_device_luids() (obs.dll 公开导出)
     -> 启动子进程 obs-qsv-test.exe <luid0> <luid1> ...
  -> 注册 4 组 (texture + _soft internal fallback) obs_encoder_info

obs_qsv_create_tex() [obs-qsv11.c:836]
  -> 若 OBS 渲染卡非 Intel / AV1 不支持 / 无 NV12|P010 纹理 / CPU 缩放:
     obs_encoder_create_rerouted(encoder, "obs_qsv11_hevc_soft")
  -> 否则 obs_qsv_create(..., useTexAlloc=true)
     -> qsv_encoder_open() -> new QSV_Encoder_Internal() -> Open()
        -> Initialize() [common_utils_windows.cpp:18]
        -> CreateHWDevice() [common_directx11.cpp:63]
        -> MFXVideoCORE_SetHandle() + MFXVideoCORE_SetFrameAllocator()
        -> InitParams() -> Query() -> AllocateSurfaces() -> Init() -> GetVideoParam() -> InitBitstream()
```

通过 `dumpbin /IMPORTS` 检查本机 `C:\Program Files\obs-studio\core\obs-qsv11\obs-qsv11.dll` 证实：
1. **`libvpl` 为静态链接进 `obs-qsv11.dll`**（导入表中无 `libvpl.dll` / `vpl.dll`）。这意味着独立插件静态链接 `libvpl` 不会与官方插件产生 DLL 版本冲突。
2. **`obs-qsv11.dll` 仅导入 `obs.dll` 公开导出符号**（含 `enum_graphics_device_luids`、`os_get_executable_path_ptr`、`obs_encoder_create_rerouted`、`obs_avc_find_startcode` 等）以及 `d3d11.dll`、`dxgi.dll`、`w32-pthreads.dll`、`ole32.dll`、`ADVAPI32.dll`、`KERNEL32.dll`。**完全不链接 `d3d9.dll` 或 `dxva2.dll`**。

### 2.2 官方 `obs-qsv11` 中核实的具体缺陷与结构性障碍

以下全部为对照 OBS 33.0.3 源码行号核实的客观缺陷：

| # | 源码位置 | 缺陷 / 障碍描述 | 对多适配器需求的影响 |
|---|---|---|---|
| 1 | `common_utils_windows.cpp:22,58,129` + `QSV_Encoder_Internal.cpp:929-930` | `MFXLoad()` 创建的 `loader` 被直接丢弃（`UNUSED_PARAMETER(data)`、`ReleaseSessionData` 为空桩）；`ClearData()` 在第 889 行已调 `m_pmfxENC->Close()` 后，第 929 行再次误调 `MFXVideoENCODE_Close(m_session)` 而**从未调用 `MFXClose(m_session)`**。 | 每次启停录制/重启回放均泄漏整个 VPL session、loader 及内部线程（即上游 PR #13771 / Issue #13803）。 |
| 2 | `obs-qsv11.c:107` + `QSV_Encoder_Internal.cpp:70-71` + `common_directx11.cpp:7-14` | `g_QsvLock`、`g_GFX_Handle`、`g_numEncodersOpen`、`g_pD3D11Device`、`g_pD3D11Ctx`、`g_pDXGIFactory`、`g_pAdapter`、`allocResponses` 全部为**进程级全局单例**。 | 无法同时持有不同 GPU 的 D3D11 设备，也不能与多实例安全隔离。 |
| 3 | `obs-qsv-test.cpp:76-89` + `common_utils_windows.cpp:26-51` + `common_directx11.cpp:31-60` | 假定 `DXGI Intel 序号 == VPL MFXEnumImplementations 序号 == MFX_IMPL_HARDWAREx 序号`。`GetIntelDeviceAdapterHandle()` 仍用旧版 `MFXQueryIMPL` 枚举 `MFX_IMPL_HARDWARE..HARDWARE4` 反查 `EnumAdapters(adapterNum)`。 | **在本机已直接复现失效**：`GameViewer` IDD 虚拟显示器产生了 `[2]` 号重复 B580，导致 `obs-qsv-test.exe` 把 `[2]` 错标为 `is_intel=true, supports_hevc=false` 且提前终止循环。 |
| 4 | `QSV_Encoder_Internal.cpp:91-123` | 构造函数强制对 **未过滤的 0 号实现** `MFXCreateSession(loader, 0, &m_session)` 查询 `m_ver`，并把结果写入所有实例。 | 在本机异构双卡（B580=API 2.17, UHD 770=API 2.15）下会错误地把 B580 的版本号用于 UHD 770。 |
| 5 | `QSV_Encoder_Internal.cpp:102-103` + `common_directx11.cpp:262-264,333-353` | Windows 构造函数无视 `useTexAlloc=false` 强行设置 `m_bUseD3D11=true; m_bUseTexAlloc=true`。普通帧路径 `Encode()` 调用 `simple_lock()` 映射了一个**仅声明 `D3D11_CPU_ACCESS_READ`** 且以 **`D3D11_MAP_READ`** 映射的 staging texture，然后 `LoadNV12()` 直接向该只读指针 `memcpy` 写入像素！ | 违反 D3D11 规范（仅靠 Intel 驱动非 Debug 层宽松容忍才偶然工作）。 |
| 6 | `QSV_Encoder_Internal.cpp:249-255` + `libvpl/api/vpl/mfxcommon.h:261-270` | 仅在 `platform.CodeName >= MFX_PLATFORM_DG2 (46)` 时启用 `LowPower = MFX_CODINGOPTION_ON`。而 UHD 770 报告 `MFX_PLATFORM_ALDERLAKE_S (43)` `< 46`。 | **致命性能陷阱（经本机实测证实）**：UHD 770 HEVC 1440p60 TU4 在 `LowPower=OFF`（VME）下仅 **62.2 fps**（濒临掉帧），开启 `LowPower=ON`（VDENC）飙升至 **211.1 fps（3.4×）**！ |
| 7 | `QSV_Encoder_Internal.cpp:735-765,797,901,911` + `obs-qsv11.c:1197,1214` | `delete`（非 `delete[]`）释放 `new mfxU8[]`（C++ UB）；`while` 同步循环若执行 >1 次会覆盖 `*pBS` 丢包；`MFX_ERR_NOT_ENOUGH_BUFFER` 未扩容重试；`obs_qsv_encode` 拒绝 `frame==NULL` 未做 EOS 排空输出。 | 若直接复制官方代码会同时继承大量历史债务与 UB。 |

---

## 3. 对前期交接文档结论的核对与修正 [关键修订]

| 议题 | 前期交接文档判断 | 本轮源码/实测核查结果 | 判定 |
|---|---|---|---|
| 官方 Windows 普通帧是否走 D3D9 / SysMem | 认为 `common_utils_windows.cpp` 仍有 D3D9 分支，但构造函数强制 `m_bUseTexAlloc=true`，需核实真实路径 | **确认并深化**：`common_directx9.cpp` 已于 2024-11-01 (`bce98b607`) 移除，`obs-qsv11.dll` 不链接 `d3d9.dll`；`common_utils_windows.cpp:115` 的 D3D9 分支是无法到达的死代码。Windows 普通帧实际走了 `m_bUseTexAlloc=true` 的外部分配器，且存在 `D3D11_MAP_READ` 写入违规。 | **修正 + 深化** |
| UHD 770 编码路径（`LowPower` / VDENC） | 前期材料未识别 `LowPower` 在 UHD 770 上的决定性影响 | **重大补充**：UHD 770 (`Plat=43`) 在官方逻辑下不会开 `LowPower=ON`，导致 1440p60 仅 62 fps；开启 VDENC (`LowPower=ON`) 后达 211 fps（即使 TU1 也达 172.6 fps）。 | **重大新发现** |
| 系统内存输入 vs VPL 内部显存输入 | 提出路径 A（`SysMem`）与路径 B（`VplInternalVidMem`）待测，未预判优劣 | **实测明确分出胜负**：VPL 2.x 内部显存分配（`MFXMemory_GetSurfaceForEncode` + `Map(MFX_MAP_WRITE)`）比 `SysMem` 在 UHD 770 上快 **1.83×**（211 vs 115.5 fps），在 B580 上快 **1.51×**（312 vs 207 fps），且完全省去外部分配器。 | **实验定论** |
| 重复启停时的资源生命周期 | 建议验证 `Close` / `Unload` 顺序以防泄漏 | **实测发现驱动级细节**：正确调用 `MFXVideoENCODE_Close -> MFXClose -> Release D3D11 -> MFXUnload` 可保证线程数与内存完全平稳，但 UHD 770 驱动每次会话仍有约 +12 handles 残留；而若跨会话复用同一个 `ID3D11Device`，虽然句柄增长降至 +1.75/次，却会引发 **+13 MB/次私有内存持续增长**！因此必须坚持**每编码器实例独立创建/销毁 `ID3D11Device`**。 | **重大新发现** |
| `ma3uk/obs-qsv-onevpl` 代码质量 | 认为其有现代 VPL 表面设计，待复核 | **源码审计发现严重缺陷**：`hw_d3d11.cpp:266,285` 对成员变量显式调用 `~vector()` 造成析构时 double-destruct UB；`obs-qsv-onevpl-encoder-internal.cpp:150` 未创建 `QSVLoaderConfig[7]` 即对其设属性；依赖私有头文件 `libvpl-private`；仍用 `MFX_IMPL_HARDWAREx` 映射。**不适合作为代码基础**。 | **确认并补充证据** |
| `HEIHUAa/obs-qsv-onevpl-boost` (`df720ee`) | 发现 `DestroyPluginContext` 锁内 `delete Context` 及 `GPUNum` 缺陷 | **100% 源码复核确认**（`obs-qsv-onevpl-encoder.cpp:131-160`, `19-106`），且 `encoder-internal.cpp` 膨胀至 6981 行（内含 H.264 量化矩阵 SPS 重写器、二次转码器、ROI 编辑器等）。**绝不作为代码基础**。 | **完全确认** |
| `obs-qsv-lowpower`（前期未覆盖） | 未提及 | **新发现生态参考**：2026-11-08 发布的 OBS 33 独立 QSV 插件，仅 20 行 CMakeLists 即完成独立编译链接 `obs.lib + w32-pthreads.lib + static libvpl`，验证了 OBS 33 独立构建的可行性；但它未解决多适配器或全局状态/泄漏问题。 | **新增生态情报** |
| `Smart_Replay_Mover` 与 OBS 配置 | 提及旧系统曾用自维护分支与 30 分钟回放 | **本机核实更新**：当前为官方 `v2.21.1`，回放配置为 `18000s / 9999 MiB`，4 音轨 `hybrid_mp4`。 | **现状更新** |

---

## 4. 其他 OBS 编码器与替代技术路线调研 [客观事实]

### 4.1 OBS 官方 `obs-nvenc` 与 `obs-ffmpeg`（AMF）的架构启示

- **`obs-nvenc`（`plugins/obs-nvenc/nvenc.c`, `nvenc-d3d11.c`, `nvenc-cuda.c`）**：
  - 采用**完全按实例管理 D3D11/CUDA 设备**的设计（无全局设备单例）。
  - 通过 `obs_encoder_create_rerouted()` 在“同卡纹理路径”和“跨卡/非纹理回退路径 (`_soft`)”之间无缝切换；当指定不同 GPU 时，走普通帧路径并用目标 GPU 的设备句柄编码。
- **`obs-ffmpeg`（`plugins/obs-ffmpeg/texture-amf.cpp`）**：
  - 同卡走 D3D11 共享纹理，跨卡或非 AMD 渲染卡直接 `obs_encoder_create_rerouted` 到 `h265_fallback_amf`。
- **`libobs` 普通帧与纹理管线（`libobs/obs-video.c`, `libobs/obs-encoder.c`, `libobs-d3d11/d3d11-texture2d.cpp`）**：
  - `libobs-d3d11` 对纹理编码器创建 `D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX` 共享句柄（**不支持跨适配器打开**，已在本机实验证实 `OpenSharedResource` 在 B580 -> UHD 770 返回 `0x80070057 E_INVALIDARG`）。
  - 对于普通帧编码器（不设 `OBS_ENCODER_CAP_PASS_TEXTURE`），`libobs` 在渲染 GPU（B580）上用 shader 完成 RGBA -> NV12 转换，再通过 staging texture 回读至 CPU 内存（2560×1440@60 NV12 理论净荷 **331.78 MB/s**），由 `video_output` 线程调用 `encoder->info.encode()`。
  - **关键事实**：OBS 的普通帧回调契约不需要修改 `libobs` 任何一行代码，且完全保留原生捕获、4 路音轨、`hybrid_mp4`、`Replay Buffer` 和 `Smart_Replay_Mover`。

### 4.2 替代方案排查结果

1. **基于 OBS 内置 FFmpeg（`avcodec-62.dll`）的 `hevc_qsv`**：**不可行**。本机实测 OBS 33.0.3 的 `avcodec-62.dll` **未启用 `libvpl`/`libmfx`**（`hevc_qsv/h264_qsv/av1_qsv` 均不存在）。若自带整套 FFmpeg DLL，不仅体积暴增 35+ MB，还存在与 OBS 同名 `avcodec`/`avutil` 符号冲突与维护负担。
2. **Windows Media Foundation（`hevc_mf` / MFT）**：OBS 内置 `avcodec-62.dll` 虽含 `hevc_mf`，但 MF HEVC 硬件 MFT 对 Intel 专有参数（ICQ 恒定质量、TU1–TU7、VDENC `LowPower` 显式开关、B-frame pyramid）控制力极弱且黑盒化，跨卡设备选择需自建 `IMFDXGIDeviceManager` + `MFT_ENUM_FLAG_HARDWARE` 枚举，反而不如直接调用标准 `libvpl` 清晰可控。
3. **D3D12 Cross-Adapter Shared Heap / 零拷贝**：理论上可通过 D3D12 `D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER`（行主序布局）实现 GPU-to-GPU 传输，但 `libobs` 渲染端是 D3D11 `SHARED_KEYEDMUTEX`（无 D3D12 导出接口），要打通必须改造 `libobs-d3d11` 或在插件内做 D3D11-on-12 桥接 + 布局转换 + 跨适配器 Fence 同步，复杂度极高且在 UMA 核显上跨 PCIe 传输本就走系统内存。**明确不纳入首版，仅在 P3 实测证明 CPU 回读确实成为瓶颈时再评估**。
4. **独立外部进程管线（FFmpeg / QSVEnc 管道）**：适合作为离线对照工具，但无法原生无缝接入 OBS 5 小时内存即时回放（Replay Buffer）与 `Smart_Replay_Mover` 工作流。

---

## 5. 许可证与构建合规性核查 [客观事实]

- **`intel/libvpl`**：**MIT 许可证**，可静态链接至任意 GPLv2 兼容插件，无传染性冲突。
- **`libobs`**：**GPLv2+**；任何链接 `obs.lib` 的独立 OBS 插件分发二进制时应采用 **GPLv2（或 GPLv2+）** 许可证。
- **`obs-qsv11` 源码**：2015 年 Intel 原始文件为 BSD/GPLv2 双许可（且 `QSV11-License-Clarification-Email.txt` 已记录 Intel 法务确认开源后不适用 NDA 条款），后续 OBS 社区贡献按 GPLv2+。
- **OBS 33 独立插件构建与安装布局**：
  - 独立插件只需链接 `obs.lib` + 静态 `vpl.lib` + 系统库（`d3d11`, `dxgi`, `dxguid`, `cfgmgr32`, `advapi32`），无需 `w32-pthreads`（可用 C++17 `std::mutex`）也无需 `obs-qsv-test.exe` 子进程。
  - 安装遵循 OBS 33 新布局：常规安装 `%ProgramData%\obs-studio\plugins\<id>\<id>.dll` + `data\`；Portable 测试环境 `<OBS-portable>\plugins\<id>\<id>.dll` + `data\`（与生产 OBS 完全隔离）。
