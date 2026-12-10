# Design

## Context

本项目为面向 Windows x64、OBS Studio 33+（基线 `33.0.3`）的独立 Intel QSV 多适配器硬件编码插件，许可证采用 `GPL-2.0-or-later`。项目背景与动机见 [proposal.md](proposal.md)，前期源码审计与本机双 GPU（Intel Arc B580 + Intel UHD 770，HAGS 开启）实测证据详见 `docs/research/01-environment-and-baseline.md` 至 `04-architecture-options-and-roadmap.md`。

关键既有硬件事实与约束：
- 本机双 Intel GPU 处于不同驱动分支与 VPL API 版本（Arc B580 `32.0.101.9175` / API 2.17；UHD 770 `32.0.101.7095` / API 2.15），且存在 IDD 虚拟显示器导致的 DXGI 同名重复适配器（不同 LUID、无 VPL 实现）。
- 跨卡 `ID3D11Device::OpenSharedResource` 实测返回 `0x80070057` (`E_INVALIDARG`)，跨 GPU 编码必须通过 OBS 普通帧（`encoder_frame`）回调完成。
- UHD 770 在 HEVC 1440p60 TU4 下 `LowPower=OFF`（VME）仅 62.2 fps，开启 `LowPower=ON`（VDENC）可达 208–221 fps（TU1 亦达 172.6 fps）。
- VPL 2.x 内部显存分配（`MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map(MFX_MAP_WRITE)`）在 UHD 770 和 B580 上分别比 `MFX_IOPATTERN_IN_SYSTEM_MEMORY` 快 1.83× 和 1.51×，且完全省去外部分配器。
- 反复 `MFXUnload()` 会因 `libmfx64-gen.dll` 重载触发持续句柄泄漏（+12/+18 句柄/次），而跨会话复用 `ID3D11Device` 会引发 +13 MB/次私有内存增长；“单固定过滤模块级 `mfxLoader` + 每编码器实例独立 `ID3D11Device` 与 `mfxSession`”实测达到 +0 句柄/次与内存平稳。

## Goals / Non-Goals

**Goals:**
- 建立清晰、低耦合、按多 Codec 与 NV12/P010 可扩展方式组织的 C++17 插件架构，先在 P1 端到端交付并验证 `obs_qsv_ma_hevc`（HEVC SDR NV12）。
- 彻底消除官方 `obs-qsv11` 的 7 类结构性缺陷（全局单例、Session/Loader 泄漏、易错位适配器索引、D3D11 `MAP_READ` 写入违规、跨卡版本号混用、缺失 `LowPower` 控制、无上限 `DEVICE_BUSY` 死循环）。
- 与官方 `obs-qsv11` 100% 隔离共存，不修改 `libobs` 或日常 OBS 环境，全部在 `_sandbox/` Portable OBS 33.0.3 中完成构建与验证。

**Non-Goals:**
- P1 阶段不交付 P010/Main10、HDR10 元数据、ROI、H.264 与 AV1（架构预留清晰扩展点，P1.5 紧随补齐）。
- v1 不实现运行时动态改码率（`OBS_ENCODER_CAP_DYN_BITRATE` / `MFXVideoENCODE_Reset`）、同卡纹理共享路径（`OBS_ENCODER_CAP_PASS_TEXTURE`）、D3D12 跨卡共享堆、VPP 滤镜或 OBS <33 / 非 Windows 兼容层。

## Decisions

### Decision 1: 模块分层与代码结构（最小必要抽象）

采用 4 个清晰职责单元，不引入过度分层或框架化抽象：

```text
src/
├── plugin-main.cpp        # OBS 模块入口 (obs_module_load / unload)、locale、注册 obs_qsv_ma_hevc
├── vpl-runtime.hpp/.cpp   # 单模块级固定过滤 mfxLoader + 互斥锁 + 物理 Intel 适配器发现与三层解析
├── vpl-encoder.hpp/.cpp   # 每实例独立 D3D11 + mfxSession + VPL 2.x 内部显存编码管线与任务环
└── obs-hevc-encoder.cpp   # OBS obs_encoder_info 适配层：属性/默认值、帧投递、包/时间戳/头转换与错误上报
data/locale/
├── en-US.ini
└── zh-CN.ini
```

- **理由**：将 VPL 底层与 OBS C 回调隔离，便于核心解析逻辑（如三层设备匹配、时间戳换算、缓冲扩容）脱离 OBS 运行时进行轻量单元测试，同时总核心代码控制在 ~900–1300 行以内。
- **替代方案**：修补/提取官方 `obs-qsv11` 或 Fork `ma3uk`/`Boost`；因历史债务与 UB 过多均已淘汰（见 `docs/research/02-ecosystem-and-code-audit.md`）。

### Decision 2: 单模块级固定过滤 `mfxLoader` + 每实例独立 `ID3D11Device` / `mfxSession`

- **Loader 管理**：`VplRuntime` 在模块首次加载（或懒初始化并持有至 `obs_module_unload()`）时创建唯一 `mfxLoader`，仅设置一次固定通用过滤条件：
  - `mfxImplDescription.Impl = MFX_IMPL_TYPE_HARDWARE`
  - `mfxImplDescription.VendorID = 0x8086`
  - `mfxImplDescription.AccelerationMode = MFX_ACCEL_MODE_VIA_D3D11`
  初始化后**永不调用** `MFXCreateConfig` / `MFXSetConfigFilterProperty`（因 `libvpl` 源码证实 `m_configCtxList` 为累加不可移除）。
- **并发与会话创建**：编码器打开时在 `VplRuntime` 互斥锁保护下，通过目标适配器的不可变 `implIdx` 调用 `MFXCreateSession(loader, implIdx, &session)`，随后立即释放锁（编码帧过程完全无全局锁，支持多实例跨卡真并发）。
- **每实例独占资源与严格销毁顺序**：每个编码器实例独占 `ComPtr<ID3D11Device>`、`ComPtr<ID3D11DeviceContext>`、`mfxSession`、任务环与码流缓冲；销毁时严格执行：
  1. 排空在途 `syncp`（Drain）
  2. `MFXVideoENCODE_Close(session)`
  3. `MFXClose(session)`
  4. `d3dCtx.Reset()` -> `d3dDev.Reset()`
  5. 模块卸载 `obs_module_unload()` 时再执行 `MFXUnload(loader)`。
- **替代方案**：每实例 `MFXLoad`/`MFXUnload`（实测触发 +12/+18 句柄/次泄漏）或全局复用 `ID3D11Device`（实测触发 +13 MB/次私有内存持续增长）；均已通过本机实验排除。

### Decision 3: 基于 `DeviceLUID` 交叉匹配与三层持久化设备解析

- **发现阶段**：遍历模块 `mfxLoader` 的所有实现（`MFX_IMPLCAPS_IMPLDESCSTRUCTURE` + `MFX_IMPLCAPS_DEVICE_ID_EXTENDED`），提取 `implIdx`、`ApiVersion`、`MediaAdapterType`、`VendorID`、`DeviceID`、`PCIDomain/Bus/Device/Function`、`DeviceLUID` 及支持编码格式列表；再遍历 DXGI `IDXGIFactory1::EnumAdapters1`（跳过 `DXGI_ADAPTER_FLAG_SOFTWARE`），仅以 `AdapterLuid == DeviceLUID` 精确关联，读取 `SubSysId`、`Revision` 和显示名称。这天然过滤掉无 VPL 实现的 IDD 虚拟显示副本。
- **OBS 渲染卡识别**：通过 `obs_get_video_info(&ovi)` 与 `enum_graphics_device_luids`（已核实为 `obs.dll` 公开导出）获取当前 OBS 渲染卡 LUID，用于新建配置时优先默认预选**首个非 OBS 渲染卡的可用 Intel GPU**。
- **持久化键格式**：`pci:<vendor4>:<device4>:<subsys8>@<domain4>:<bus2>:<dev2>.<fn1>`（小写十六进制，例如 `pci:8086:a780:d0001458@0000:00:02.0`）。
- **三层解析**：
  1. **Tier 1（精确匹配）**：`Vendor + Device + SubSys + PCI BDF` 全匹配且支持目标 Codec。
  2. **Tier 2（拓扑漂移唯一型号重匹配）**：精确 BDF 未命中，但当前枚举结果中**唯一存在 1 张**匹配 `Vendor + Device + SubSys`（若 SubSys 为 0 则退化为 `Vendor + Device`）且支持目标 Codec 的物理设备 -> 绑定该设备并打印 `LOG_WARNING` 记录旧/新 PCI 地址。
  3. **Tier 3（显式失败）**：命中 >1 张（同型号多卡歧义）或 0 张（移除/禁用/不支持 Codec） -> 设置清晰的 `obs_encoder_set_last_error()` 并返回失败，**绝不静默切换其他 GPU 型号**。
- **双向核验**：`D3D11CreateDevice(selectedAdapter, D3D_DRIVER_TYPE_UNKNOWN, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, ...)` 创建成功后，反向通过 `IDXGIDevice->GetAdapter()->GetDesc()` 校验 LUID 与目标 `DeviceLUID` 一致，并开启 `ID3D10Multithread::SetMultithreadProtected(TRUE)` 后绑定 `MFXVideoCORE_SetHandle`。

### Decision 4: VPL 2.x 内部显存表面、参数协商与码流正确性

- **输入表面路径**：`IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY`；每帧调用 `MFXMemory_GetSurfaceForEncode(session, &surf)` -> `surf->FrameInterface->Map(surf, MFX_MAP_WRITE)` -> 按 `surf->Data.Pitch` 逐行拷贝 NV12 的 Y（`H` 行）与 UV（`H/2` 行）-> `Unmap(surf)` -> `EncodeFrameAsync` -> 立即 `surf->FrameInterface->Release(surf)`（VPL 内部持有引用直至硬件完成编码）。
- **参数与默认值**：通用项默认值严格对齐官方 `obs-qsv11.c:163-183`（`CBR`, `5000/6000 Kbps`, `TU4`, `profile=main`, `keyint_sec=0`->240, `latency=normal`, `bframes=3`, `repeat_headers=false`）。扩展项 `low_power` 默认 `"auto"`：
  - `"auto"`：优先请求 `MFX_CODINGOPTION_ON`，若 `Query`/`Init` 返回不支持则回退 `MFX_CODINGOPTION_UNKNOWN` 重试。
  - `"on"` / `"off"`：按用户值请求，经 `Query -> Init -> GetVideoParam` 回读最终生效值；若驱动覆盖用户请求（如某卡仅支持 `ON`），继续编码并以 `LOG_WARNING` 输出请求值与生效值。
- **LookAhead 协商**：`latency="low"`（请求 `LookAheadDepth=30`）与 `"normal"`（请求 `LookAheadDepth=60`）仅在 `CBR`/`VBR` 下尝试设置 `mfxExtCodingOption2::LookAheadDepth`；若 `Query`/`Init` 失败（如本机 B580 在 CBR+LA 实测返回 `-2`），则将 `LookAheadDepth` 置 `0`（VPL 文档语义：交由驱动默认）并重试 `Query -> Init`，最终通过 `GetVideoParam` 回读并记录实际生效的 `LookAheadDepth`。
- **码流头、`repeat_headers` 与时间戳**：
  - 初始化后通过 `MFXVideoENCODE_GetVideoParam` + `MFX_EXTBUFF_CODING_OPTION_VPS` + `MFX_EXTBUFF_CODING_OPTION_SPSPPS` 拼接 `VPS + SPS + PPS` 作为 OBS `extra_data`。
  - HEVC 设置 `IdrInterval = 1`（每个 I 帧为 IDR）；当 OBS 输出层传入 `repeat_headers = true` 时，同时设置 `mfxExtCodingOption2::RepeatPPS = MFX_CODINGOPTION_ON`，并在输出 IDR 包时校验包首部是否包含 VPS/SPS/PPS（若驱动未重复输出，则自动在 IDR 包前注入缓存的 `VPS+SPS+PPS`，从根源规避类似 OBS #12713 的参数集缺失问题）。
  - 时间戳换算沿用 OBS 90 kHz 整数舍入公式（`ts_obs_to_mfx` / `ts_mfx_to_obs`），正确填充 `packet->pts`、`packet->dts`、`packet->keyframe`（`MFX_FRAMETYPE_IDR`）与 `packet->priority`（I=`HIGHEST`, P/REF=`HIGH`, 其余=`DISPOSABLE`）。
- **码流缓冲与 `BRCParamMultiplier`**：
  - 初始单槽缓冲容量：`std::max<size_t>(frame_nv12_bytes, (size_t)actual.mfx.BufferSizeInKB * 1000 * std::max<mfxU16>(1, actual.mfx.BRCParamMultiplier))`（例如 1440p 下至少 ~5.5 MiB）。
  - 若 `EncodeFrameAsync` 返回 `MFX_ERR_NOT_ENOUGH_BUFFER`，将当前任务槽缓冲区倍增（上限仅做防溢出/OOM 保护，如 256 MiB）后重试提交，不硬编码过小静态上限。

### Decision 5: 进展感知的异步同步与异常策略

- **任务环大小**：`poolSize = std::max<mfxU16>(4, actual.AsyncDepth)`；采用 FIFO 环形队列，确保绝不覆盖未消费的已完成数据包（修复官方 `obs-qsv11` `while` 循环潜在覆盖 `*pBS` 隐患）。
- **进展感知的 60 秒超时预算**：
  - `SyncOperation` 与 `MFX_WRN_DEVICE_BUSY` 共享基于单次编码调用“最后一次前向进展”起算的 **60,000 ms** 初始超时预算（对齐官方 OBS 保护长期 Replay Buffer 的耐心，不因短时尖峰误清空数小时回放缓存）。
  - 遇到 `MFX_WRN_DEVICE_BUSY` 时：若任务环中存在未同步的队首 `syncp`，**优先尝试同步消费队首任务**以释放硬件管线与表面槽位（取得实际进展则推进状态）；否则休眠 1 ms 后重试，累计无进展耗时超过 60 秒即终止。
  - `MFX_ERR_MORE_DATA` 正常返回 `true` 且 `*received_packet = false`；遇到 `MFX_ERR_DEVICE_LOST` / `MFX_ERR_DEVICE_FAILED` / `MFX_ERR_ABORTED` 或无进展超时，记录详细 VPL 状态与适配器信息、调用 `obs_encoder_set_last_error()` 并返回 `false`，交由 `libobs` 干净停止输出（不隐式重建会话、不静默换卡）。
- **明确不声明 `OBS_ENCODER_CAP_DYN_BITRATE`**：不实现运行时 `MFXVideoENCODE_Reset()`，从根源避免 OBS #14169 死锁与本机已复现的 `Reset()` 失败。

### Decision 6: 独立 CMake 构建与 `_sandbox/` 隔离验证

- 参考 `obs-qsv-lowpower` 已验证的 OBS 33 轻量构建模式，根 `CMakeLists.txt` 接受 `-DOBS_SDK_DIR`（或 `OBS_SOURCE_DIR` + `OBS_LIB_DIR`）与 `-DVPL_SOURCE_DIR`（默认指向 `_refs/libvpl`），静态编译链接 `VPL`，动态链接 `obs.lib` 与 Windows 系统库（`d3d11`, `dxgi`, `dxguid`, `cfgmgr32`, `advapi32`），无需 `w32-pthreads`（直接使用 C++17 `std::mutex`）也无需 `obs-qsv-test.exe`。
- 产出遵循 OBS 33 插件目录结构：`obs-qsv-multiadapter/obs-qsv-multiadapter.dll` + `obs-qsv-multiadapter/data/locale/*.ini`，直接部署到 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/` 进行隔离测试。

## Risks / Trade-offs

- **[Risk] 真实游戏高负载下普通帧回读（331.8 MB/s PCIe + ~1.5 ms/帧拷贝）对帧时间 P99/1% Low 的影响尚未实测** → **Mitigation**：P1 仅交付最小高可靠跨卡编码闭环，保留原生 `obs-qsv11` 不动；在 P3 通过 PresentMon + WPR/WPA 实测真实游戏对照数据后再决定后续投入优先级。
- **[Risk] 跨代 Intel GPU 驱动在 `LookAheadDepth`、`LowPower` 或 `repeat_headers` 上存在行为差异** → **Mitigation**：禁止写死机器特化假设；所有参数均走 `Query -> Init -> GetVideoParam` 核验与日志落盘，并对 `LookAhead` 失败自动降级、对 `repeat_headers` 增加 IDR 头存在性校验兜底。
- **[Risk] OBS 33.0.3 官方二进制未直接附带 `obs.lib` 导入库** → **Mitigation**：在 `_sandbox/` 隔离目录中通过 OBS 33.0.3 官方 `obs-deps` / `obs-studio` 源码或从 `obs.dll` 导出定义（`dumpbin /exports` + `lib /def`）生成匹配的 33.0.3 导入库，并验证全部导入符号严格属于 `obs.dll` 公开 ABI。
- **[Risk] 当单个 OBS 编码调用在 `DEVICE_BUSY` 后消费了队首包并同时产出新包时，OBS 单次 `encode()` 仅能返回 1 个 `encoder_packet`** → **Mitigation**：单次 `encode()` 至多消费 1 个队首 `syncp` 并将其作为本次 `*packet` 返回，若此时任务环仍未释放出槽位才同步等待下一个并暂存至内部待发包队列（先吐队列再同步新任务），确保任意 B 帧/排空场景下 **0 丢包**。

## Migration Plan

本项目为全新独立插件，不替代或迁移现有官方 `obs-qsv11` 配置：
- **隔离测试部署**：将构建产物复制至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/`；回滚只需删除该目录。
- **日常环境部署（仅在 P2/P3 验收完成且经用户明确同意后）**：按 OBS 33 规范安装至 `%ProgramData%\obs-studio\plugins\obs-qsv-multiadapter\`，卸载只需删除该目录，官方 `obs-qsv11` 全程不受影响。
