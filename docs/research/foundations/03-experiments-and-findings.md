# 03. 本机多适配器 VPL 隔离实验记录与数据

> **实验日期**：2026-12-10（UTC+8）  
> **实验环境**：独立工作区 `experiments/vpl-probe/`，未触碰系统 OBS 配置、插件或驱动；全部在 MSVC 19.52.37032.0 + CMake 4.3.1 + Ninja + 静态链接 `libvpl` v2.17.0 (`ec718e8`) 下编译运行。

---

## 1. 实验源码与复现命令

- 源码文件：
  - [CMakeLists.txt](../../../experiments/vpl-probe/CMakeLists.txt)
  - [vpl_probe.cpp](../../../experiments/vpl-probe/vpl_probe.cpp)
  - [vpl_probe_extra.cpp](../../../experiments/vpl-probe/vpl_probe_extra.cpp)
  - [handle_check.cpp](../../../experiments/vpl-probe/handle_check.cpp)
  - [feature_matrix.cpp](../../../experiments/vpl-probe/feature_matrix.cpp)
- 构建命令（在 VS 2026 x64 Developer Prompt 下）：
  ```powershell
  cmake -S experiments/vpl-probe -B experiments/vpl-probe/build -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build experiments/vpl-probe/build
  ```
- 运行命令：
  ```powershell
  Set-Location experiments/vpl-probe/build
  .\vpl_probe.exe
  .\vpl_probe_extra.exe
  ```

---

## 2. 实验一：DXGI 与 Intel VPL 多适配器枚举对照 [实测结果]

### DXGI `IDXGIFactory1::EnumAdapters1` 输出

| 序号 | 设备名 | Vendor:Device | Flags | LUID | 显存 / 显示输出 |
|---|---|---|---|---|---|
| `[0]` | Intel Arc B580 Graphics | `8086:E20B` | `0x0` | `0x0000000000015823` | 12118 MiB，`\\.\DISPLAY1` |
| `[1]` | Intel UHD Graphics 770 | `8086:A780` | `0x0` | `0x0000000000015C6A` | 128 MiB，无输出 |
| `[2]` | Intel Arc B580 Graphics | `8086:E20B` | `0x0` | `0x000000000001E08B` | 12118 MiB（IDD 虚拟显示代理副本） |
| `[3]` | Microsoft Basic Render Driver | `1414:008C` | `0x2` (SW) | `0x0000000000015C3E` | 0 MiB |

### VPL `MFXEnumImplementations` 输出（过滤条件：`HARDWARE` + `0x8086` + `VIA_D3D11`）

| VPL 序号 | ImplName | API 版本 | DeviceID | 类型 | `LUIDValid` / `DeviceLUID` | PCI BDF | 编码能力 | 加载的 DriverStore 运行时 |
|---|---|---|---|---|---|---|---|---|
| `VPL[0]` | `mfx-gen` | **2.17** | `0xE20B` | `DISCRETE` | `1` / `0x0000000000015823` | `0000:03:00.0` | AVC / HEVC / AV1 / VP9 | `iigd_dch_d.inf_amd64_c97642900856f9fd\libmfx64-gen.dll` |
| `VPL[1]` | `mfx-gen` | **2.15** | `0xA780` | `INTEGRATED` | `1` / `0x0000000000015C6A` | `0000:00:02.0` | AVC / HEVC / VP9（**无 AV1**） | `iigd_dch.inf_amd64_ca1d801a9a32c684\libmfx64-gen.dll` |

**实验结论**：
1. **`libvpl` 2.17 可在同一进程内同时发现并加载两套不同分支的 Intel DriverStore 运行时**（Arc `2.17` 与 legacy 核显 `2.15`）。
2. **`mfxExtendedDeviceId.DeviceLUID` 与 DXGI `AdapterLuid` 精确 1:1 匹配**，且天然过滤掉了 DXGI `[2]` 号虚拟显示副本（`0x1E08B`）与软件适配器 `[3]`。
3. **持久化设备身份可用 `VendorID:DeviceID + PCI(Domain:Bus:Device.Function)`**（例如 `8086:A780@0000:00:02.0`），启动时解析为当次 `DeviceLUID` 并绑定对应的 `IDXGIAdapter1`。

---

## 3. 实验二：HEVC 2560×1440@60 ICQ=28 TU4 B=2 NV12 编码矩阵 [实测结果]

测试条件：120 帧合成动态渐变+棋盘格 NV12（非全黑/静止帧，真实产生码率与运动估计），`GopPicSize=120`, `GopRefDist=3`（2 B 帧 + `MFX_B_REF_PYRAMID`）, `AsyncDepth=4`, Rec.709 Partial，完整 EOS 排空输出。

| 设备 | 筛选方式 | 内存路径 | 请求 `LowPower` | 实际 `LowPower` | Init 耗时 | 编码总耗时 (120f) | 吞吐 (fps) | 平均帧拷贝 | 输出包 / IDR / B | 码流大小 | 结果 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| **B580** (`Plat=52`, API 2.17) | `DeviceLUID` | `VplIntVidMem` | `AUTO` | `ON` | 617.3 ms | 1003.6 ms (冷启动) | 119.6 fps | 0.92 ms | 120/1/79 | 1,571,270 B | **PASS** |
| **B580** | `DeviceLUID` | `VplIntVidMem` | `ON` | `ON` | 611.6 ms | 384.4 ms | **312.2 fps** | 0.64 ms | 120/1/79 | 1,571,270 B | **PASS** |
| **B580** | `DeviceLUID` | `VplIntVidMem` | `OFF` | `ON` (驱动强制) | 606.1 ms | 381.0 ms | **315.0 fps** | 0.60 ms | 120/1/79 | 1,571,270 B | **PASS** |
| **B580** | `DeviceLUID` | `SysMem` | `ON` | `ON` | 636.4 ms | 579.2 ms | 207.2 fps | 0.60 ms | 120/1/79 | 1,571,270 B | **PASS** |
| **UHD 770** (`Plat=43`, API 2.15) | `DeviceLUID` | `VplIntVidMem` | `AUTO` | **`OFF` (VME)** | 648.9 ms | **1930.5 ms** | **62.2 fps** | **12.68 ms** | 120/1/79 | 1,663,044 B | **PASS（濒临实时下限）** |
| **UHD 770** | `DeviceLUID` | `VplIntVidMem` | `OFF` | **`OFF` (VME)** | 586.8 ms | **1909.9 ms** | **62.8 fps** | **12.51 ms** | 120/1/79 | 1,663,044 B | **PASS（濒临实时下限）** |
| **UHD 770** | `DeviceLUID` | `VplIntVidMem` | `ON` | **`ON` (VDENC)** | 1061.3 ms | **568.3 ms** | **211.1 fps** | **1.52 ms** | 120/1/79 | 2,813,196 B | **PASS（3.4× 加速）** |
| **UHD 770** | `DeviceLUID` | `SysMem` | `ON` | `ON` (VDENC) | 1055.0 ms | 1038.8 ms | 115.5 fps | 0.64 ms | 120/1/79 | 2,813,196 B | **PASS** |
| **UHD 770** | `DXGIIdx(1)` | `VplIntVidMem` | `ON` | `ON` (VDENC) | 586.3 ms | 271.3 ms (60f) | **221.2 fps** | 1.47 ms | 60/1/39 | 1,442,428 B | **PASS** |

### UHD 770 VDENC（`LowPower=ON`）Target Usage 扫描（1440p60 ICQ=28，120 帧）

| Target Usage | 实际接受参数 | 120 帧总耗时 | 吞吐 (fps) | 相对 60 fps 余量 |
|---|---|---|---|---|
| **TU1（最高质量）** | `TU1`, `LowPower=ON (16)` | 695.4 ms | **172.6 fps** | **2.88×** |
| **TU4（平衡）** | `TU4`, `LowPower=ON (16)` | 576.0 ms | **208.3 fps** | **3.47×** |
| **TU7（最快）** | `TU7`, `LowPower=ON (16)` | 227.3 ms | **527.9 fps** | **8.80×** |

### 实验二核心结论

1. **必须使用 VPL 2.x 内部显存分配（`MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map(MFX_MAP_WRITE)` / `Unmap` / `Release`）**：
   - 在 UHD 770 上比 `MFX_IOPATTERN_IN_SYSTEM_MEMORY` 快 **1.83×**（211 vs 115.5 fps），在 B580 上快 **1.51×**（312 vs 207 fps）；
   - **完全不需要手写 `mfxFrameAllocator` 与 staging texture 池**，代码量减少数百行且彻底规避 D3D11 规范违规；
   - Bitstream 缓冲区大小必须遵循 `max(floor, GetVideoParam.mfx.BufferSizeInKB * 1000)`（实测 1440p ICQ 下 4 MB 缓冲区直接触发 `MFX_ERR_NOT_ENOUGH_BUFFER (-5)`，至少需要 ~5.5+ MB）。
2. **UHD 770 上 `LowPower=ON`（VDENC 固定功能编码器）是 1440p60 流畅运行的关键前提**：
   - `LowPower=OFF/AUTO`（VME/EU）在 1440p60 TU4 下仅 62 fps，且出现严重 `Map()` 阻塞（12.6 ms/帧），实战游戏负载下极易编码跳帧；
   - `LowPower=ON`（VDENC）连 **TU1** 都能达到 **172.6 fps**，TU4 达 **208–221 fps**，且每次帧写入仅 **~1.5 ms**；
   - 注意同为 `ICQ=28` 时，UHD 770 VDENC 体积高于 B580 与 UHD 770 VME（2.81 MB vs 1.57/1.66 MB），后续 P3 评测画质时需按等效码率/质量标定，不能仅按相同 ICQ 数值直接对比。

---

## 4. 实验三：跨适配器 D3D11 共享纹理、码流解码、双卡并发与泄漏隔离 [实测结果]

### 4.1 跨适配器 `ID3D11Device::OpenSharedResource`

- 在 B580 上创建 `2560x1440 NV12 D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX`（与 `libobs-d3d11` 完全一致）：`hr=0x00000000`
- 在另一个 B580 `ID3D11Device` 上打开（同卡）：`hr=0x00000000` (**SUCCEEDED**)
- 在 UHD 770 `ID3D11Device` 上打开（跨卡）：**`hr=0x80070057` (`E_INVALIDARG`, FAILED)**

> **结论**：实证确认 OBS 原生 `encode_texture2` 共享纹理路径无法跨 B580 -> UHD 770 使用，跨卡编码必须走普通帧（raw `encoder_frame`）路径。

### 4.2 码流规范性与硬件解码验证

- Annex-B NAL 单元统计（`out_B580.h265` 与 `out_UHD770.h265` 完全一致）：
  - `1 VPS (32) + 1 SPS (33) + 1 PPS (34) + 1 IDR_W_RADL (19) + 79 TRAIL_R (1) + 40 TRAIL_N (0)` = **120 帧 + 3 头 NAL**。
- VPL 硬件 HEVC 解码验证（`MFXVideoDECODE`）：
  - `out_B580.h265`：`2560x1440`, `profile=1 (Main)`, **120/120 帧完整解码**。
  - `out_UHD770.h265`：`2560x1440`, `profile=1 (Main)`, **120/120 帧完整解码**。

### 4.3 同进程双卡并发会话与重复启停泄漏隔离

- **双卡同时打开（B580 + UHD 770 各自独立 `ID3D11Device` + `mfxLoader` + `mfxSession`）**：**PASS**，互相无干扰（可与 OBS 原生 QSV 并存）。
- **UHD 770 20 次完整启停+编码压测**：**20/20 PASS**，平均每次周期 `942.7 ms`（含 init + 10 帧编码 + drain + close）。
- **20–25 次重复启停资源泄漏隔离测试**：

| 测试循环（UHD 770，x20–25 次） | 句柄变化 | 线程变化 | 私有内存变化 | 工程解读 |
|---|---|---|---|---|
| 完整周期：每轮新建/销毁 `D3D11 + mfxLoader + mfxSession + ENCODE`（x25） | `254 -> 542` (**+12/次**) | `5 -> 5` (**+0**) | 第 10 轮后 `227 -> 233 MB` (**基本平稳**) | 内存与线程零泄漏；驱动内部每会话残留约 12 个内核句柄（100 次重启约 1200 句柄，远低于 Windows 上限） |
| Loop A：仅 `D3D11CreateDevice` / `Release`（x20） | `242 -> 242` (**+0**) | `4 -> 4` (**+0**) | `133 -> 32 MB` (**+0**) | D3D11 本身零泄漏 |
| Loop B：仅 `MFXLoad` / `MFXUnload`（x20） | `242 -> 242` (**+0**) | `4 -> 4` (**+0**) | `32 -> 32 MB` (**+0**) | `libvpl` 静态调度器本身零泄漏 |
| Loop C：复用同一 `ID3D11Device + mfxLoader`，仅循环 `MFXCreateSession + ENCODE_Init/Close + MFXClose`（x20） | `262 -> 297` (+1.75/次) | `6 -> 6` (**+0**) | **`60 -> 319 MB` (+13 MB/次持续上涨！)** | **严重警告**：跨会话长期复用同一 `ID3D11Device` 会导致 UHD 770 驱动内存无法随会话释放！ |
| **补充实验（[handle_check.cpp](../../../experiments/vpl-probe/handle_check.cpp)）**：60 轮 UHD 770（含仅 Session 与完整 Encode）+ 20 轮 B580 + 3s 静置 | UHD 770 严格线性 **+12/次**（60 轮 `+720`，静置不降）；B580 严格线性 **+18/次**（20 轮 `+361`） | 平稳 | 静置 3s 后回落至 `45–55 MB` | **证实是持续性泄漏**（非有限缓存、非延迟回收），根因在于每次 `MFXUnload()` 触发 Intel `libmfx64-gen.dll` 的 `FreeLibrary`/`LoadLibrary` 重载周期！ |
| **最优解实测（`ReuseLoader + FreshD3D` x20）**：**保留 `mfxLoader` 常驻** + **每轮新建/销毁 `ID3D11Device` 与 `mfxSession`** | **第 1 轮 `182 -> 203`（一次性初始化），第 1~20 轮全程 `203 -> 203`（严格 +0.00/次！）** | 平稳 | 第 20 轮静置 2s 后回落至 **`29 MB`**（基线 `24 MB`） | **同时实现 0 句柄泄漏 + 0 内存泄漏**，并省去每次重启回放重载 DriverStore DLL 的开销！ |

> **最终确立的资源生命周期架构（由实测直接证明）**：
> - **`mfxLoader`**：按模块生命周期常驻复用（固定通用过滤条件 `IMPL_TYPE_HARDWARE + VendorID 0x8086 + VIA_D3D11`，初始化后不再变更过滤条件，经互斥锁保护按不可变 `implIdx` 调用 `MFXCreateSession`，仅在 `obs_module_unload()` 时 `MFXUnload`），彻底消除反复卸载重载 Intel `libmfx64-gen.dll` 触发的 +12/+18 句柄/次泄漏。
> - **`ID3D11Device` + `ID3D11DeviceContext` + `mfxSession`**：**每编码器实例独立创建并在销毁时彻底释放**（严格逆序 `MFXVideoENCODE_Close -> MFXClose -> Release D3D11`），彻底避免跨会话复用 `ID3D11Device` 导致的 +13 MB/次私有内存增长。

---

## 5. 实验四：单共享 `mfxLoader` 双卡并发与官方功能增量可行性矩阵 [实测结果]

源码：[feature_matrix.cpp](../../../experiments/vpl-probe/feature_matrix.cpp)

### 5.1 单固定过滤模块级 `mfxLoader` 双卡并发（B580 + UHD 770 同时打开 × 10 轮）

- 过滤条件在初始化时固定为 `Impl=HARDWARE + VendorID=0x8086 + Accel=VIA_D3D11`（不动态追加 `MFXCreateConfig`，因 `libvpl` 源码 `mfx_dispatcher_vpl_loader.cpp:1774` 证实 `m_configCtxList` 为累加且不可移除）。
- **实测结果**：`Result=PASS`（10/10 轮双卡同时打开并校验 `Platform` 归属正确），**`handles 194 -> 194 (delta=+0)`**，**`priv 30 -> 27 MB`**。

### 5.2 各功能在 VPL 2.x 内部显存后端上的实测支持矩阵（1080p60, `LowPower=ON`, 12 帧）

| 功能项 | Arc B580 (`API 2.17`) | UHD 770 (`API 2.15`) | 增量实现复杂度与实测结论 |
|---|---|---|---|
| HEVC NV12 ICQ + `repeat_headers` | **PASS** (12/12, hdr=103B) | **PASS** (12/12, hdr=103B) | **极低**（~15 行；且 `obs-ffmpeg-mux.c:374` 证实为 OBS 内部复用器契约） |
| HEVC P010 SDR (`Main10`) | **PASS** (12/12, hdr=104B) | **PASS** (12/12, hdr=104B) | **极低**（~15 行：FourCC/10-bit/Shift=1 + 2 字节像素行宽拷贝） |
| HEVC P010 HDR10（PQ + MDCV + CLLI） | **PASS** (12/12, hdr=104B) | **PASS** (12/12, hdr=104B) | **低**（~35 行纯 `mfxExtBuffer` 映射；OBS #12805 属 Linux VAAPI 问题，Windows D3D11 VPL 正常） |
| HEVC ICQ + ROI (`mfxExtEncoderROI`) | **PASS** (12/12) | **PASS** (12/12) | **低**（~25 行：`obs_encoder_get_roi_increment` + `mfxEncodeCtrl`） |
| AVC (H.264) NV12 ICQ | **PASS** (12/12, hdr=44B) | **PASS** (12/12, hdr=42B) | **低**（后端 >90% 复用；增量仅 SPS/PPS 提取、AVC NAL 优先级修补与 `IdrInterval=0`） |
| AV1 NV12 & P010 HDR10 | **PASS** (12/12, hdr=18B) | **FAIL** (`q=-3/i=-15`，硬件不支持) | **低**（仅需按适配器 `supports_av1` 门控 + QP×4 + 4K tile 列数） |
| CBR + `LookAheadDepth=30` (VDENC) | **FAIL** (`i=-2`，需特定 BRC 参数或降级) | **PASS** (`LA=30, LP=16`) | **中等**（跨代驱动差异明显，必须基于 `Query`/`Init` 做显式校验与无 LA 降级） |
| CBR 动态改码率 (`MFXVideoENCODE_Reset`) | **FAIL**（即便已 Drain 仍失败） | **FAIL**（即便已 Drain 仍失败） | **高风险**（与 OBS #14169 / PR #12481 一致：`Reset()` 对 BRC/缓冲字段联动及排空有严格驱动要求，处理不当会引发永久 `DEVICE_BUSY` 挂死） |
