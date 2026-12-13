# Design

## Context

本项目为面向 Windows x64、OBS Studio 33+（开发与验证基线 `33.0.3`，上游 commit `f2aa9ce69caa7239ef26660b5889de4f53d9880e`）的独立 Intel QSV 多适配器硬件编码插件，许可证采用 `GPL-2.0-or-later`，静态链接固定版本的 `intel/libvpl` 2.x（基线 commit `ec718e8ede859f16d29c3cdeba3a3025031bc83d`，API 2.17）。项目背景与动机见 [proposal.md](proposal.md)，前期源码审计与本机双 GPU（Intel Arc B580 + Intel UHD 770，HAGS 开启）实测证据详见 [01-environment-and-baseline.md](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/foundations/01-environment-and-baseline.md) 至 `04-architecture-options-and-roadmap.md`。

关键既有硬件事实与证据边界：
- 本机双 Intel GPU 处于不同驱动分支与 VPL API 版本（Arc B580 `32.0.101.9175` / API 2.17；UHD 770 `32.0.101.7095` / API 2.15），且存在 IDD 虚拟显示器导致的 DXGI 同名重复适配器（不同 LUID、无 VPL 实现）。
- 跨卡 `ID3D11Device::OpenSharedResource` 实测返回 `0x80070057` (`E_INVALIDARG`)，跨 GPU 编码必须通过 OBS 普通帧（`encoder_frame`）回调完成。
- 在**独立合成帧微基准**（`experiments/vpl-probe/vpl_probe.cpp`）中，UHD 770 HEVC 1440p60 TU4 下 `LowPower=OFF`（VME）仅 62.2 fps，开启 `LowPower=ON`（VDENC）可达 208–221 fps（TU1 亦达 172.6 fps）；VPL 2.x 内部显存分配（`MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map(MFX_MAP_WRITE)`）在 UHD 770 和 B580 上分别比 `MFX_IOPATTERN_IN_SYSTEM_MEMORY` 快 1.83× 和 1.51×。
- 在**独立会话生命周期探针**（`handle_check.cpp`）中，反复 `MFXUnload()` 会因 `libmfx64-gen.dll` 重载触发持续句柄泄漏（+12/+18 句柄/次），跨会话复用 `ID3D11Device` 会引发 +13 MB/次私有内存增长，而“单固定过滤模块级 `mfxLoader` + 每编码器实例独立 `ID3D11Device` 与 `mfxSession`”在 20 轮 Init/Close 复测中达到 +0 句柄/次与内存平稳。**注意**：该探针未提交实际编码帧，且完整 OBS 渲染/回读/编码/录制/回放链路尚未在真机运行，将在 P1 集成任务中执行含真实编码帧的 25 轮后端测试与 >= 50 轮 Portable OBS 实测验收。

## Goals / Non-Goals

**Goals:**
- 建立清晰、低耦合、按多 Codec 与 NV12/P010 可扩展方式组织的 C++17 插件架构，先在 P1 端到端交付并验证 `obs_qsv_ma_hevc`（HEVC SDR NV12）。
- 彻底消除官方 `obs-qsv11` 的 7 类结构性缺陷（全局单例、Session/Loader 泄漏、易错位适配器索引、D3D11 `MAP_READ` 写入违规、跨卡版本号混用、缺失 `LowPower` 控制、无上限 `DEVICE_BUSY` 死循环）。
- 与官方 `obs-qsv11` 100% 隔离共存（包括同进程双路同时编码与安全退出），不修改 `libobs` 或日常 OBS 环境，全部在 `_sandbox/` Portable OBS 33.0.3 中完成构建与验证。

**Non-Goals:**
- P1 阶段不交付 P010/Main10、HDR10 元数据、ROI、H.264 与 AV1（架构预留清晰扩展点，P1.5 紧随补齐）。
- v1 不实现运行时动态改码率（`OBS_ENCODER_CAP_DYN_BITRATE` / `MFXVideoENCODE_Reset`）、同卡纹理共享路径（`OBS_ENCODER_CAP_PASS_TEXTURE`）、D3D12 跨卡共享堆、热插拔刷新框架、守护子进程/热恢复、VPP 滤镜或 OBS <33 / 非 Windows 兼容层。

## Decisions

### Decision 1: 模块分层与代码结构（最小必要抽象）

采用 4 个清晰职责单元，不引入过度分层或框架化抽象，亦不设无意义的代码行数硬指标：

```text
src/
├── plugin-main.cpp        # OBS 模块入口 (obs_module_load / unload)、locale、注册 obs_qsv_ma_hevc
├── vpl-runtime.hpp/.cpp   # 单模块级固定过滤 mfxLoader + 互斥锁 + 物理 Intel 适配器发现与三层解析
├── vpl-encoder.hpp/.cpp   # 每实例独立 D3D11 + mfxSession + VPL 2.x 内部显存编码管线与状态机
└── obs-hevc-encoder.cpp   # OBS obs_encoder_info 适配层：属性/持久化/默认值、帧格式与包/时间戳/头转换
data/locale/
├── en-US.ini
└── zh-CN.ini
```

- **理由**：将 VPL 底层与 OBS C 回调隔离，便于核心解析逻辑（三层设备匹配、时间戳换算、缓冲扩容、IDR 注入、超时预算状态机）脱离 OBS 运行时进行独立单元测试与后端真机矩阵验证。
- **替代方案**：修补/提取官方 `obs-qsv11` 或 Fork `ma3uk`/`Boost`；因历史债务与 UB 过多均已淘汰（见 [02-ecosystem-and-code-audit.md](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/foundations/02-ecosystem-and-code-audit.md)）。

### Decision 2: 单模块级固定过滤 `mfxLoader` + 每实例独立资源与分路径清理

- **Loader 管理与快照绑定**：`VplRuntime` 在模块首次加载（或首次使用时懒初始化并持有至 `obs_module_unload()`）时创建唯一 `mfxLoader`，仅设置一次固定通用过滤条件：
  - `mfxImplDescription.Impl = MFX_IMPL_TYPE_HARDWARE`
  - `mfxImplDescription.VendorID = 0x8086`
  - `mfxImplDescription.AccelerationMode = MFX_ACCEL_MODE_VIA_D3D11`
  初始化后**永不调用** `MFXCreateConfig` / `MFXSetConfigFilterProperty`（`libvpl` 源码证实 `m_configCtxList` 为累加不可移除）。
- **并发与会话创建**：适配器枚举与 `MFXCreateSession(loader, implIdx, &session)` 共享 `VplRuntime` 互斥锁保护，且 `implIdx` 严格限定于该模块级 `mfxLoader` 快照内使用，不跨 Loader 持久化；会话创建后立即释放锁，编码过程完全无全局锁以支持多实例真并发。运行期硬件拓扑发生物理变化时明确要求重启 OBS，不引入热插拔框架。
- **每实例独占资源与四类独立生命周期路径**：每个编码器实例通过 RAII（或等价确定性资源守卫）独占 `ComPtr<ID3D11Device>`、`ComPtr<ID3D11DeviceContext>`、`mfxSession`、任务环与码流缓冲，并严格区分：
  1. **OBS 正常 `void destroy(data)`**：OBS 在停止输出时先断开视频连接再调用 `void destroy(data)`（`obs-encoder.c:412-450, 766-784`），没有向输出层交付任意尾包的公开契约。`destroy` 仅负责资源收尾（`Close() noexcept`，且所有 OBS C-ABI 回调外层统一拦截 C++ 异常防止跨越 C 边界）：在有界预算（1000 ms）内向 VPL 执行内部 `NULL` 表面 flush 并同步释放缓冲中的重排表面（丢弃字节、不回传 OBS 包；若某在途同步失败则保留 `inFlight` 状态直至 Close，并记录完整 `CloseDiagnostics` 供诊断；本机实测表明跳过此内部 flush 会导致 Intel VPL 2.15 驱动每次会话残留 `+1` 内核句柄，执行后双卡 `NO-DRAIN`/`WITH-DRAIN` 与部分初始化失败均严格为 `+0` 句柄/次）-> `MFXVideoENCODE_Close` -> `MFXClose` -> `d3dCtx.Reset()` -> `d3dDev.Reset()`。
  2. **致命错误/超时后销毁（`m_fatalError == true`）**：跳过冗余 EOS drain，且**绝不**在 `destroy` 中重新开启一轮 60 秒等待；直接按 VPL Close 生命周期执行 `MFXVideoENCODE_Close` -> `MFXClose` -> 释放 D3D11 资源，避免释放驱动仍引用的表面或内存。
  3. **部分初始化失败或配置重试**：经 RAII 逆序清理（若已 Init 则先 `MFXVideoENCODE_Close`，再 `MFXClose` 与 D3D11 释放），保证任意失败路径零泄漏。
  4. **独立后端测试 EOS Drain**：在 `VplEncoder` 中提供仅供独立后端测试/单元验证调用的显式 `Drain()` 接口（提交 `NULL` 表面直至 `MFX_ERR_MORE_DATA` 并同步全部在途任务），与 OBS `encode()`/`destroy()` 契约明确分离。
  5. **模块卸载**：仅在 `obs_module_unload()` 中执行 `MFXUnload(loader)`。

### Decision 3: 基于 `DeviceLUID` 交叉匹配、持久化边界与双向绑定验证

- **发现与物理去重**：在 `VplRuntime` 锁内遍历 `mfxLoader` 实现（`MFX_IMPLCAPS_IMPLDESCSTRUCTURE` + `MFX_IMPLCAPS_DEVICE_ID_EXTENDED`），校验 `LUIDValid != 0`、有效 PCI BDF、以及支持 VPL 2.x 内部显存接口（`ApiVersion.Major >= 2`）；读取 `implIdx`、`ApiVersion`、`MediaAdapterType`、`VendorID`、`DeviceID`、`PCIDomain/Bus/Device/Function`、`DeviceLUID` 及支持编码格式列表；再遍历 DXGI `IDXGIFactory1::EnumAdapters1`（跳过 `DXGI_ADAPTER_FLAG_SOFTWARE`），仅以 `AdapterLuid == DeviceLUID` 精确关联读取 `SubSysId`、`Revision` 和显示名称。所有候选计数与 UI 列表按**去重后的物理 `LUID`** 组织，天然过滤无 VPL 实现的 IDD 虚拟显示副本。
- **OBS 渲染卡识别与回退（Q1）**：通过 `obs_get_video_info(&ovi)` + `enum_graphics_device_luids`（`libobs/util/windows/device-enum.c:6-20`，按 `ovi.adapter` 重新枚举 DXGI 推导渲染卡 LUID，非直接读取活动 `gs_device_t`）尝试识别当前 OBS 渲染卡 LUID。首次无用户配置时优先预选**首个非 OBS 渲染卡的可用 Intel GPU**；若视频尚未初始化、`ovi.adapter` 无法可靠匹配或在 IDD/渲染重建场景下无法确认渲染卡，则确定性回退至首个非独显（集成）Intel GPU 或首个可用 Intel GPU，并记录清晰日志说明选择依据。
- **持久化键与 UI 状态分离（B3）**：
  - 键格式：`pci:<vendor4>:<device4>:<subsys8>@<domain4>:<bus2>:<dev2>.<fn1>`（小写十六进制，如 `pci:8086:a780:d0001458@0000:00:02.0`）。
  - 严格区分**无用户配置**（`!obs_data_has_user_value(settings, "adapter_id")`）、**已有用户配置**与**已保存设备不可用**：
    - 仅设置 `obs_data_set_default_string` 在 OBS 中不会落盘为确定用户值（`obs-data.c:722-725, 1145-1147`）；首次预选并保存配置时，必须将选中的具体物理设备键写入设置对象，避免下次启动拓扑变化时默默漂移。
    - 当已保存设备当前不可用时，属性下拉框保留该键值并展示为 `[Unavailable] <saved_key>`，严禁被 `modified_callback` 或默认值静默覆盖。
- **严格三层解析顺序（B3）**：
  1. **Tier 1（精确身份优先）**：先按 `Vendor + Device + SubSys + PCI BDF` 在全部已发现物理设备中查找精确匹配（**不先按 Codec 过滤**）。若该物理卡仍在但不支持目标 Codec（或 `Init` 失败），立即报错终止，绝不伪装为 BDF 漂移去匹配另一张卡。
  2. **Tier 2（PCI 拓扑漂移唯一重匹配）**：仅当精确 BDF 未命中时，先在全部去重物理 `LUID` 中统计匹配 `Vendor + Device + SubSys`（若 SubSys 为 0 则退化为 `Vendor + Device`）的物理设备数量（**不先按 Codec 过滤，避免掩盖同型号多物理卡歧义**）；**仅当唯一存在 1 张同型号物理卡**且该卡支持目标 Codec 时，才绑定该卡并打印 `LOG_WARNING` 记录旧/新 PCI BDF。
  3. **Tier 3（显式失败）**：命中 >1 个同型号唯一物理 LUID（歧义）、唯一命中卡不支持目标 Codec 或 0 个（移除/禁用） -> 通过 `obs_encoder_set_last_error()` 返回明确错误，**绝不静默切换至其他 GPU 型号**。
- **双向绑定验证（B3）**：
  - `D3D11CreateDevice(selectedAdapter, D3D_DRIVER_TYPE_UNKNOWN, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, ...)` 创建后，反向通过 `IDXGIDevice->GetAdapter()->GetDesc()` 核验 LUID，并启用 `ID3D10Multithread::SetMultithreadProtected(TRUE)`。
  - 同时校验 `MFXCreateSession`、`MFXVideoCORE_SetHandle` 返回值，并通过 `MFXVideoCORE_QueryPlatform` / `MFXQueryVersion` 核对目标 `DeviceId` 与 API 版本；在真机集成测试中进一步结合 GPU 引擎活动与 OBS 日志验证真实编码归属，不把 D3D11 对象创建成功本身等同于 VPL 执行归属证据。

### Decision 4: 帧格式、参数协商、码流头与缓冲安全

- **OBS 帧格式、尺寸与时间戳契约（S1）**：
  - 实现 `get_video_info` 显式请求 `VIDEO_FORMAT_NV12`，令 `libobs` 自动转换 `I420`/`BGRA` 等 8-bit SDR 格式（不自建 VPP）；在 `create()` 中拦截 P1 不支持的 10-bit/16-bit（如 `P010`/`P216`/`P416`/`RGBA16F`）或 HDR 色彩空间（`PQ`/`HLG`），调用 `obs_encoder_set_last_error()` 并拒绝启动，不静默错编。
  - 始终使用 `obs_encoder_get_width`/`height`（支持缩放输出）与考虑 `frame_rate_divisor` 后的有效帧率/时基，按 16 字节对齐编码尺寸并正确设置 `CropW`/`CropH` 与 SDR 色彩范围/VUI（Full/Partial、709/601 等）。
  - 拷贝输入帧时分别以 `frame->linesize[0]`（Y 平面 `H` 行）和 `frame->linesize[1]`（UV 平面 `H/2` 行）按 `surf->Data.Pitch` 逐行拷贝。
  - 读取 VPL 码流与 extra_data 时始终遵循 `bs.Data + bs.DataOffset` 与 `bs.DataLength`，不假设 `DataOffset == 0`。
  - 时间戳换算使用 OBS 90 kHz 整数舍入公式（支持 `59.94 fps` 等非整数帧率及 B 帧负初始 DTS），输出 `packet->pts`、`packet->dts`、`packet->keyframe`（`MFX_FRAMETYPE_IDR`）与 `packet->priority`（I=`HIGHEST`, P/REF=`HIGH`, 其余=`DISPOSABLE`），测试中验证解码序 DTS 严格单调与原帧 PTS 1:1 无重复缺失。
- **输入表面与返回值检查（B2）**：
  - `IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY`；每帧调用 `MFXMemory_GetSurfaceForEncode(session, &surf)` -> `Map(MFX_MAP_WRITE)` -> 拷贝 -> `Unmap` -> `EncodeFrameAsync` -> `Release`。严格检查每一步返回值（含内部表面分配背压/超时），任何步骤失败均按 RAII 释放已获取表面，不泄漏不忽略。
- **参数默认值与有界配置协商（S2）**：
  - 通用默认值对齐官方 `obs-qsv11.c:163-183`（`CBR`, `5000/6000 Kbps`, `TU4`, `profile=main`, `keyint_sec=0`->240, `latency=normal`, `bframes=3`, `repeat_headers=false`），扩展项 `low_power` 默认 `"auto"`。
  - 仅在明确属于配置不支持的返回码（如 `MFX_ERR_UNSUPPORTED` / `MFX_ERR_INVALID_VIDEO_PARAM`，以及限定于 `LookAheadDepth > 0` 路径下的 Intel Arc 驱动已知特例 `MFX_ERR_NULL_PTR (-2)`）时，针对 `low_power="auto"`（优先 `ON` -> 失败回退 `UNKNOWN`）或 `CBR`/`VBR` 下 `LookAheadDepth`（30/60 -> 失败置 `0` 交由驱动默认）执行**有界配置重试**，不把所有 `Query`/`Init` 错误一概归因于 LA 或 LowPower。
  - 重试前必须保留原始请求参数并确保编码器处于已关闭干净状态再重新 `Query -> Init -> GetVideoParam`。
  - **严格拒绝静默退化**：若驱动返回 `MFX_WRN_PARTIAL_ACCELERATION`，或经 `GetVideoParam` 回读发现驱动擅自变更了 Codec、RateControl、像素格式或分辨率，则拒绝启动并报错，绝不伪装为正常独立硬件编码；对于允许的驱动调优项（如 `LowPower` 或 `LookAheadDepth` 覆盖），记录 `LOG_WARNING` 输出请求值与最终生效值后继续。
- **码流头与 `repeat_headers`（Q2）**：
  - 初始化后通过 `MFXVideoENCODE_GetVideoParam` + `MFX_EXTBUFF_CODING_OPTION_VPS` + `MFX_EXTBUFF_CODING_OPTION_SPSPPS` 提取并分别缓存 `VPS`、`SPS`、`PPS` 及其拼接结果作为 OBS `extra_data`。
  - HEVC **无条件设置 `IdrInterval = 1`**（即使 `repeat_headers == false`，亦对齐官方 QSV 保证正常录制与 Replay Buffer 产生周期性 IDR 关键帧）。
  - 经源码核实，`obs-ffmpeg-mux.c:371-377` 在 `obs_output_initialize_encoders` 之前通过 `obs_encoder_update` 写入 `repeat_headers`，因此 `create()` 可在初始化前正确读取。P1 不实现运行时 `update`/Reset，故运行期对已被其他输出共享的活动编码器动态切换 `repeat_headers` 明确不支持（文档化边界，不引入热 Reset）。
  - 当 `repeat_headers == true` 时，同时设置 `mfxExtCodingOption2::RepeatPPS = MFX_CODINGOPTION_ON`；输出 IDR 包时逐一解析 Annex-B 起始码（`00 00 01` / `00 00 00 01`）与 HEVC NAL 类型（`(hdr >> 1) & 0x3F`），**分别检测 VPS(32)、SPS(33)、PPS(34) 的存在性，仅补齐缺失的参数集**（避免部分参数集已存在时整组重复注入），并保持 `AUD(35，如有) -> VPS -> SPS -> PPS -> 切片/其他 NAL` 的合法 Annex-B 顺序。
- **码流缓冲与扩容保护（B2）**：
  - 初始单槽容量：`std::max<size_t>(frame_nv12_bytes, (size_t)actual.mfx.BufferSizeInKB * 1000 * std::max<mfxU16>(1, actual.mfx.BRCParamMultiplier))`。
  - 仅当槽位处于**空闲且无在途 `syncp`** 时才允许在 `MFX_ERR_NOT_ENOUGH_BUFFER` 路径下翻倍扩容（检查 `mfxU32` 上限与 256 MiB OOM 保护及分配失败）；严禁触碰或扩容正在 `IN_EXECUTION` 的在途槽位缓冲。

### Decision 5: 有界队列、统一异步状态机与异常边界（B1 & B2）

- **稳定态有界 FIFO 队列与独立输出缓冲（B1）**：
  - 任务环大小：`poolSize = std::max<mfxU16>(4, actual.AsyncDepth)`（`ultra-low` 下遵循协商后的 `AsyncDepth=1`，任务环保持足够槽位避免槽争用）。
  - 维护有界 FIFO **待发包队列**（`pendingPackets`）与插件自持的**单次输出缓冲**（`outputPacketBuf`）：每次 `encode()` 返回给 OBS 的 `packet->data` 指向 `outputPacketBuf`（在下一次 `encode()` 或 `destroy()` 前保持绝对有效，绝不直接指向可能被复用/扩容的任务环槽位）。
  - **每次 `encode()` 契约**：必须接收并提交本次输入帧（或明确报错返回 `false`），不得为了先吐队列而丢弃/跳过输入帧；若本次 `EncodeFrameAsync` 返回 `MFX_ERR_MORE_DATA` 但 `pendingPackets` 非空，仍须弹出队首已完成包并返回 `*received_packet = true`，仅在队列为空时返回 `*received_packet = false`。
- **统一 `(status, syncp, input_accepted)` 状态机与剩余 60 秒无进展预算（B2）**：

| VPL 返回状态 | `input_accepted` | 规范处理 |
|---|---|---|
| `MFX_ERR_NONE` | 是 | 若 `syncp != nullptr` 入队任务环；按需同步队首已完成任务交付包 |
| `MFX_ERR_MORE_DATA` | 是 | 输入已吸收、本次无新 `syncp`（确认 `syncp == nullptr`）；若待发队列非空则吐出队首包，否则 `*received_packet = false` |
| `MFX_WRN_DEVICE_BUSY` | **否** | **绝不重复视为新完成包、绝不将外部 `syncp` 挂到空闲槽位**：① 若本次返回非空 `syncp` 且属于已知在途槽位 `pos`，按 FIFO 顺序同步释放 `0..pos` 保持解码序并入待发队列；若该 `syncp` 不属于已知在途槽位，仅将其作为等待屏障执行 `SyncOperation`（不绑定槽位、不产出包、不刷新无进展预算）；② 否则若任务环有最旧在途 `syncp`，用**剩余**无进展预算同步它（成功则入待发队列并重置无进展计时）；③ 若无在途 `syncp`，`Sleep(1)` 后重试本次输入，禁止忙等自旋 |
| `MFX_ERR_NOT_ENOUGH_BUFFER` | **否** | 确认槽位空闲（非在途）后校验上限与内存分配、翻倍该槽缓冲并重试本次提交 |
| `GetSurfaceForEncode` 返回 `MFX_ERR_ALLOC_TIMEOUT_EXPIRED` / `MFX_WRN_ALLOC_TIMEOUT_EXPIRED` 等暂时性表面背压 | **否** | 视作暂时性背压而非永久分配失败：优先同步最旧在途 `syncp` 释放内部表面，或在无在途任务时短暂休眠并计入同一剩余 60 秒无进展预算后重试 |
| `SyncOperation` 返回 `MFX_WRN_IN_EXECUTION` | — | **不算前向进展**，从同一剩余 60 秒预算扣减；严禁释放、覆盖或扩容该在途槽位的 bitstream |
| 其他未知/未验证状态（含未知正值 warning）或 `MFX_ERR_DEVICE_LOST` / `DEVICE_FAILED` / `ABORTED` / `GPU_HANG` / 60 秒无进展超时 / 永久内存分配失败 | 终止 | 不对未知状态默认消耗输入或丢帧；一律置 `m_fatalError = true`，记录详细 VPL 状态与适配器标识，调用 `obs_encoder_set_last_error()` 并返回 `false` |

- **异常与回放缓存边界说明（B2）**：
  - 60,000 ms 为插件在循环等待中的**剩余无进展等待预算**（对齐官方 OBS 保护长时回放免受短时负载尖峰误杀的耐心），**不是**针对底层内核驱动阻塞调用或 `Close()` 挂起的硬实时保证。
  - 绝不在 `encode()` 回调内调用 OBS 输出 `stop`/`shutdown` 或执行隐式会话重建/静默换卡；严格沿用返回 `false` 的原生 OBS 路径。
  - 明确记录原生 OBS 行为：`encode()` 返回 `false` 会触发 `libobs` `full_stop()`（`obs-encoder.c:1372-1399`），进而由 `obs-ffmpeg-mux.c:1180-1206` **清空尚未保存的 Replay Buffer 内存数据**。本设计不伪造“异常仍保住回放缓存”或“绝对不挂起”的虚假承诺。
- **明确不声明 `OBS_ENCODER_CAP_DYN_BITRATE`**：不实现运行时 `MFXVideoENCODE_Reset()`。

### Decision 6: 独立 CMake 构建、输出路径区分与 `_sandbox/` 隔离验证（S3 & S4）

- **固定依赖与构建**：根 `CMakeLists.txt` 默认要求构建 `obs-qsv-multiadapter.dll`（缺失对齐 OBS `33.0.3` `f2aa9ce69` 的头文件或 `obs.lib` 时直接 `FATAL_ERROR`，仅在显式传递 `-DOBS_QSV_MA_BACKEND_ONLY=ON` 时跳过 DLL 仅构建核心库与独立测试），接受 `-DOBS_SOURCE_DIR` / `-DOBS_LIB_DIR` 与 `-DVPL_SOURCE_DIR`（默认 `_refs/libvpl`，固定于 `ec718e8ede859f16d29c3cdeba3a3025031bc83d`），静态编译链接 `VPL`，动态链接 `obs.lib` 与 Windows 系统库（`d3d11`, `dxgi`, `dxguid`, `cfgmgr32`, `advapi32`），无需 `w32-pthreads` 或 `obs-qsv-test.exe`。构建产物验证 DLL 导出符号、导入表、CRT 依赖、locale 文件与真实 Portable OBS 加载。
- **OBS 输出路径区分（S3）**：根据 `AdvancedOutput.cpp:88-108, 864-917`，Hybrid MP4 文件录制使用 `mp4_output`，Replay Buffer 独立使用 `replay_buffer`（`obs-ffmpeg-mux`），二者封装实现不同，必须在验收中分别测试正常/异常停止及共享同一编码器时的并发独立性；同时明确 Hybrid MP4 异常停止不保证所有故障场景均完整收尾，且 Replay Buffer 实际时长受 `9999 MiB` 内存上限约束（5 小时仅为配置上限而非保证）。
- **目录布局**：产出遵循 OBS 33 插件目录结构（`obs-qsv-multiadapter/obs-qsv-multiadapter.dll` + `data/locale/*.ini`），直接部署到 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/`。

## Risks / Trade-offs

- **[Risk] 真实游戏高负载下普通帧回读（331.8 MB/s PCIe + ~1.5 ms/帧拷贝）对帧时间 P99/1% Low 的影响尚未实测** → **Mitigation**：P1 仅交付高可靠跨卡编码闭环并保留原生 `obs-qsv11` 不动；在 P3 通过 PresentMon + WPR/WPA 实测真实游戏对照数据后再决定后续投入优先级。
- **[Risk] 跨代 Intel GPU 驱动在 `LookAheadDepth`、`LowPower`、`repeat_headers` 或挂起超时行为上存在差异** → **Mitigation**：所有配置走 `Query -> Init -> GetVideoParam` 核验与日志落盘，拒绝 `MFX_WRN_PARTIAL_ACCELERATION` 及静默格式/码控变更，对配置类失败有界重试，对 IDR 参数集执行 AUD 安全检查与补齐。
- **[Risk] OBS `destroy()` 无尾包交付契约，正常停止时管线内尚未吐出的 B 帧/LookAhead 尾帧无法经 `destroy()` 补发** → **Mitigation**：保持 OBS 原生停止契约，在真机集成测试中通过帧序号/PTS 与原生 `obs-qsv11` 对照确认可接受的尾部延迟；完整 EOS 排空在独立后端测试中单独验证。
- **[Risk] 致命编码错误返回 `false` 将触发 OBS `full_stop()` 并清空未保存 Replay Buffer，且无法强制打断卡死的底层驱动调用** → **Mitigation**：使用 60 秒剩余无进展预算缓冲瞬时高负载尖峰，在致命状态跳过二次等待并快速清理，文档如实声明原生 OBS 边界而不引入高风险的热重建或守护子进程。

## Migration Plan

本项目为全新独立插件，不替代或迁移现有官方 `obs-qsv11` 配置：
- **隔离测试部署**：将构建产物复制至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/`；回滚只需删除该目录。
- **日常环境部署（仅在 P2/P3 验收完成且经用户明确同意后）**：按 OBS 33 规范安装至 `%ProgramData%\obs-studio\plugins\obs-qsv-multiadapter\`，卸载只需删除该目录，官方 `obs-qsv11` 全程不受影响。
