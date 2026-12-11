# 04. 候选路线评估、架构建议与后续验证路线

> 后续结果见[同卡验收](../same-adapter/08-same-adapter-texture-architecture.md)和[跨卡基线复审](../cross-adapter/10-staging-baseline-review.md)。下文的开发顺序记录当时的判断。

> **2026-12-11 后续决策：** 本文为早期历史快照。将同卡纹理交给原版 QSV、插件统一普通帧输入、同卡纹理后置到功能扩展的规划已被维护者取代；当前主线是建立同卡纹理基础及对官方 QSV 的可信对照，再解决跨卡交付。旧候选路线评级和 P1/P2/P3/P4 顺序不能当作现在的技术选型或任务授权。见 [AGENTS.md](../../../AGENTS.md)、[Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3) 与当前 Change。

> **编制日期**：2026-12-10（UTC+8）  
> **阶段定位**：前期架构探索结论（历史快照）；明确区分 **[实证结论]**、**[工程推论]** 与 **[待验证假设]**。  
> **规范更新说明**：本文保留早期探索阶段的路线对比与原始假设；其中关于句柄泄漏归因、v1/P1.5 功能范围、持久化设备标识、参数默认值及超时/销毁契约等结论，已由后续补充实验（见 `03-experiments-and-findings.md`）与正式 OpenSpec 设计（[`openspec/changes/archive/2026-12-11-p1-hevc-multiadapter-encoder/`](../../../openspec/changes/archive/2026-12-11-p1-hevc-multiadapter-encoder/) 和 `openspec/specs/`）更新并取代，请以正式规范与 `05-p1-verification-report.md` 为准。本文中的早期行数、吞吐和传输测量是历史数据，不构成当前跨版本或真实游戏性能结论。

---

## 1. 全链路数据通路与开销分析 [事实 + 推论]

在目标配置（`2560x1440 @ 60 fps`, `NV12`, `HEVC ICQ`, B580 渲染游戏与 OBS）下，三种分工的真实链路差异如下：

| 环节 | 方案 1：全独显（OBS 原生 QSV） | 方案 2：独显渲染 + 核显编码（本插件） | 方案 3：全核显（OBS 放 UHD 770） |
|---|---|---|---|
| 游戏渲染 | B580 | B580 | B580 |
| OBS 捕获与合成 | B580（Game Capture 同卡零拷贝） | B580（Game Capture 同卡零拷贝） | UHD 770（跨卡 WGC 或共享内存回读，开销大） |
| RGBA -> NV12 转换 | B580 Shader | B580 Shader | UHD 770 Shader |
| 编码前帧传输 | 同卡 `CopySubresourceRegion`（无 PCIe/CPU 拷贝） | **B580 staging 回读（331.8 MB/s PCIe）-> OBS CPU ring memcpy -> VPL `Map(WRITE)` memcpy（实测 1.5 ms/帧）** | 同卡纹理复制 |
| 视频编码引擎 | B580 Video Encode（受 B580 HAGS 调度域与功耗墙约束） | **UHD 770 VDENC（完全脱离 B580 引擎、HAGS 调度域与独显功耗墙，实测 172–221 fps 余量）** | UHD 770（需先确保开 `LowPower=ON`） |

> **[待验证假设]**：在 B580 高负载（DX12/Vulkan 游戏 + HAGS + 帧生成）下，**脱离 B580 Video Encode / HAGS 队列与功耗墙的收益**，是否大于 **331.8 MB/s PCIe 回读 + ~1.5 ms/帧 CPU 拷贝** 的开销？这无法通过理论推演回答，必须在 P3 阶段通过 PresentMon/ETW/游戏帧时间实测判定。

---

## 2. 候选实现路线综合对比 [工程评估]

| 候选路线 | 核心做法 | 优点 | 致命短板 / 维护成本 | 结论 |
|---|---|---|---|---|
| **路线 A：提取并修补 OBS 官方 `obs-qsv11`** | 复制 33.0.3 `plugins/obs-qsv11` 源码，改造全局状态、`common_directx11.cpp`、`obs-qsv-test`、泄漏、LowPower、设备选择 | 可直接复用官方属性 UI 和 packet/ROI 逻辑 | 官方代码存在 7 处实测确认的历史缺陷（全局单例、泄漏、D3D11 `MAP_READ` 违规、破损的索引映射、`delete` UB、缺少 `LowPower` 控制）。**改完这 7 处几乎等价于重写整个底层**，且仍背负旧版外部分配器包袱与双许可/上游同步摩擦。 | **不推荐**（改造面比从头写现代 VPL 后端还大） |
| **路线 B：独立 OBS 33 插件 + 现代 VPL 2.x 精简后端（推荐）** | 以独立 CMake 工程链接 `obs.lib` + 静态 `libvpl` v2.17；使用 `DeviceLUID`/PCI BDF 选卡 + `MFXMemory_GetSurfaceForEncode` 内部显存映射 + 每实例独立 D3D11/Loader/Session；首版专注普通帧 HEVC（保留原生 QSV 负责同卡纹理路径） | **代码极简（核心后端仅 ~600–900 行 C++17）**；零 `mfxFrameAllocator` 样板；零 `obs-qsv-test.exe` 子进程；零全局单例；实测 211 fps 且 20/20 压测通过；不改 OBS 核心；与原生 QSV 100% 隔离共存；天然遵循 OBS 33 插件目录结构 | 需自行保证 packet/PTS/DTS/VPS-SPS-PPS/Annex-B 与 `libobs` 契约完全正确（可精确对照官方 `obs-qsv11.c` 逻辑验证，工作量很小，仅 ~150 行）。 | **强烈推荐（主路线）** |
| **路线 C：基于 `ma3uk/obs-qsv-onevpl` 或 `HEIHUAa/Boost` 二次开发** | Fork 现有第三方插件修复 bug | 现成 UI 功能多 | `ma3uk` 已停更且含 `~vector()` UB / `libvpl-private` / 空配置句柄；`Boost` 单文件 6981 行、锁内 `delete` UB、大量非需求功能。维护债务远高于收益。 | **淘汰** |
| **路线 D：OBS 插件封装 FFmpeg `hevc_qsv`** | 自带含 `libvpl` 的 FFmpeg DLL | 跨平台封装成熟 | OBS 官方 `avcodec-62.dll` 未编译 `*_qsv`；插件自带 38 MB FFmpeg DLL 会引发符号/ABI 冲突与高维护成本。 | **淘汰** |
| **路线 E：Windows Media Foundation (`hevc_mf`)** | 调用系统 MF HEVC MFT | 无需 `libvpl` | 无法精细控制 ICQ/TU/VDENC `LowPower`/B-frame pyramid，跨卡绑定繁琐且黑盒。 | **淘汰** |
| **路线 F：D3D12 Cross-Adapter 零拷贝** | 修改 `libobs-d3d11` 或桥接 D3D12 跨卡共享堆 | 理论上可减少一次 CPU 拷贝 | 需改 `libobs` 核心或维护整个 OBS Fork；D3D11->D3D12->跨卡行主序->D3D11 桥接复杂度极高且在 UMA 核显上未必快于 1.5 ms `Map/memcpy`。 | **暂不考虑**（仅在 P3 实测证实回读是唯一瓶颈时再评估） |

---

## 3. 推荐方案（路线 B）的核心技术轮廓 [设计提案]

> 以下为供后续讨论与 OpenSpec 规范化参考的技术轮廓，**不作为最终锁定规范**。

### 3.1 模块分层（最小必要抽象）

1. **`adapter_registry`（设备枚举与持久化身份）**
   - 枚举 VPL 硬件实现（`IMPL_TYPE_HARDWARE` + `0x8086` + `VIA_D3D11`），读取 `mfxExtendedDeviceId`（`DeviceLUID`, `VendorID`, `DeviceID`, `PCIDomain/Bus/Device/Function`）与 `mfxImplDescription`（`ApiVersion`, `MediaAdapterType`, 支持的 Codec 列表）。
   - 用 `DeviceLUID` 关联 DXGI `IDXGIAdapter1`，读取友好名称与当前 OBS 渲染卡 LUID，**自动过滤 IDD 虚拟显示副本与无编码能力的适配器**。
   - **持久化标识**：保存 `pci:<vendor>:<device>@<domain>:<bus>:<dev>.<fn>`（如 `pci:8086:a780@0000:00:02.0`），与 `auto` 严格区分。显式指定设备不存在或不支持所选 Codec 时**明确报错并阻止启动，绝不静默换卡**。
2. **`vpl_encoder`（每实例独立设备/会话 + 模块级常驻 `mfxLoader`）**
   - `mfxLoader` 在模块生命周期内常驻复用（避免反复 `FreeLibrary(libmfx64-gen.dll)` 触发的驱动 +12/+18 句柄/次泄漏，实测第 1~20 轮严格 **+0 句柄/次**），仅在 `obs_module_unload()` 卸载。
   - 每个编码器实例独占：`ComPtr<ID3D11Device>` + `ComPtr<ID3D11DeviceContext>` + `mfxSession`（避免复用 `ID3D11Device` 导致的 +13 MB/次内存增长，实测 20 轮静置后回落至 `29 MB`）。
   - 选卡过滤：`mfxExtendedDeviceId.DeviceLUID` 精确匹配 + `D3D11CreateDevice(selectedAdapter, D3D_DRIVER_TYPE_UNKNOWN, D3D11_CREATE_DEVICE_VIDEO_SUPPORT)` + 反向读取 `IDXGIDevice->GetAdapter()->GetDesc()` 核对 LUID 一致性。
   - 表面路径：`MFX_IOPATTERN_IN_VIDEO_MEMORY` + `MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map(MFX_MAP_WRITE)` / `memcpy` / `Unmap` / `Release`。
   - 参数与码流：支持 `LowPower` 选项（对 iGPU 默认建议 `ON` / VDENC，可选 `OFF` / `Auto` 以供画质对比）；按 `max(8 MiB, GetVideoParam.BufferSizeInKB * 1000)` 分配任务环 bitstream 缓冲，并在遇到 `MFX_ERR_NOT_ENOUGH_BUFFER` 时动态扩容重试；正确处理 `MFX_WRN_DEVICE_BUSY`、B 帧重排（DTS/PTS 90kHz 换算）、`VPS/SPS/PPS` extra_data 提取与关闭时排空。
   - 销毁顺序（严格经实测验证）：停止接受帧 -> Drain sync points -> `MFXVideoENCODE_Close` -> `MFXClose` -> `d3dCtx.Reset()` -> `d3dDev.Reset()`（模块卸载时再 `MFXUnload`）。
3. **`obs_plugin_entry`（OBS 33 独立模块外壳）**
   - 独立模块名（如 `obs-qsv-multiadapter`）、独立编码器 ID（如 `obs_qsv_ma_hevc`）、独立日志前缀 `[obs-qsv-ma]`、独立 locale 命名空间。
   - 首版仅注册普通帧 HEVC 编码器（不设 `OBS_ENCODER_CAP_PASS_TEXTURE`），**与官方 `obs_qsv11_hevc` 并存且互不干扰**；原生 QSV 继续承担同卡纹理编码。
   - 使用 OBS 33 标准目录布局，先在隔离的 OBS 33.0.3 Portable 环境中完整验收。

---

## 4. 关键不确定性与风险清单 [诚实标注]

| 风险 / 未知项 | 现状与依据 | 缓解与验证计划 |
|---|---|---|
| **1. 真实游戏负载下跨卡是否优于同卡** | **[未实测]** 合成基准证明 UHD 770 VDENC 吞吐充裕（211 fps），但真实游戏下 B580 staging 回读（331.8 MB/s）+ CPU memcpy 对帧时间 P99/1% Low 的影响尚未知。 | **P3 核心实验**：在隔离 OBS Portable 中用 PresentMon + 真实游戏对比 T0/T1/T2（全 B580）/T3（B580 raw）/T4（B580 渲染 + UHD 770 编码）。 |
| **2. UHD 770 VDENC vs B580 的等效画质/码率差异** | **[实测线索]** 同为 `ICQ=28` 时 UHD 770 VDENC 输出体积比 B580 大 ~79%（2.81 MB vs 1.57 MB）。不同架构硬件的 ICQ 标度不可直接等价。 | **P3 质量标定**：在固定游戏录像素材上扫 UHD 770 `ICQ` / `TU1 vs TU4`，用 ffprobe/VMAF/SSIM 找到与 B580 `ICQ=28` 等效体积与画质的设定点。 |
| **3. 长时间（数小时）+ 高频回放重启的驱动稳定性** | **[部分已测]** 25 次连续启停无崩溃/无内存线程泄漏，但 UHD 770 legacy 驱动存在每会话 ~12 个句柄残留；且未测试 5 小时连续编码与 HAGS 游戏高负载并发。 | **P2 稳定性压测**：在 OBS Portable 中跑 10 分钟无丢帧测试 + 50–100 次回放启停/保存循环 + 30–60 分钟游戏实测。 |
| **4. OBS 33.0.3 插件 SDK 获取与 ABI 对齐** | **[待验证]** `obs-plugintemplate` 的 `buildspec.json` 仍停留在 `31.1.1`，而本机是 `33.0.3`。 | P1 启动时直接对齐 OBS 33.0.3 官方 `obs.lib` + `libobs` 头文件（参考 `obs-qsv-lowpower` 已验证的轻量 CMake 方式，或更新 `buildspec.json` 指向 33.0.3），在 OBS 33.0.3 Portable 中实测加载。 |
| **5. `Map(MFX_MAP_WRITE)` 在 UHD 770 下的 CPU/内存带宽优化空间** | **[实测现象]** UHD 770 上 `Map+memcpy+Unmap` 耗时 `1.5 ms/帧`（B580 为 `0.64 ms/帧`），占比 16.67 ms 帧预算的 ~9%。虽然 1.5 ms 远小于 16.67 ms，但在高 CPU 占用游戏中值得关注。 | 若 P3 性能剖析显示 `Map/memcpy` 在高负载 CPU 上偏高，可测试 AVX2 非临时写入（streaming store）或比较显式 `D3D11_USAGE_STAGING (CPU_ACCESS_WRITE)` 外部分配器是否更低。 |

---

## 5. 推荐的后续阶段性路线与停止条件

1. **决策讨论（当前阶段后）**：与用户就第 6 节中的实质性决策达成一致（必要时使用 `/grill-me` 深入推演），随后建立正式的 OpenSpec 变更规范。
2. **P1 最小 OBS Portable 原型（约 1–2 天工作量）**：
   - 下载隔离的 OBS 33.0.3 Portable ZIP（放入工作区隔离目录，绝不修改生产 OBS）；
   - 实现路线 B 的最小 HEVC 普通帧插件（仅 HEVC + 设备选择 + `LowPower` + ICQ/CBR/VBR/CQP + TU + GOP + B 帧）；
   - 验证：OBS 33.0.3 Portable 成功加载、与官方 `obs-qsv11` 共存、B580 渲染 + UHD 770 编码产出可完整解码的 `hybrid_mp4` 录制与 Replay Buffer 文件（含 4 路音轨）。
   - **停止条件**：若在 Portable 环境下出现无法定位的驱动挂死、或 `Map/Encode` 无法稳定维持 1440p60 0 跳帧，先排查根因，不继续扩展功能。
3. **P2 稳定性与资源压测**：
   - 10 分钟连续 1440p60 录制/回放（目标：0 编码跳帧、0 渲染丢帧、音画同步正常）；
   - 50–100 次回放启停与保存重启压测（监控进程内存、线程、句柄曲线及每次重启耗时）；
   - 错误路径验证（指定设备禁用/移除时的明确报错，不静默回退）。
4. **P3 真实游戏性能与画质对照（价值判定门）**：
   - 在真实游戏（DX11/DX12/Vulkan，含帧生成场景，HAGS 保持开启）中用 PresentMon + WPR/WPA 对比全独显原生 QSV vs 独显渲染+核显编码；
   - **Go/No-Go**：若跨卡方案在游戏帧时间稳定性（P95/P99/1% Low）或编码稳定性上确有可重复的真实优势，再按需规划 P4（H.264/AV1、P010/HDR、同卡自动纹理路径等）；若实测无收益，则保留轻量实用版本或诚实收尾，不盲目过度工程化。

---

## 6. 需要与用户讨论的实质性决策

以下问题涉及需求取舍与产品边界，建议在正式进入 OpenSpec 规范编写与 P1 原型开发前确认：

1. **技术路线确认**：是否同意直接采用 **路线 B（独立 OBS 33 插件 + 现代 VPL 2.x 内部显存分配后端）**，放弃修补官方 `obs-qsv11` 与二次开发 `ma3uk`/`Boost`？
2. **首版功能边界**：
   - 是否确认 P1 仅实现 **HEVC SDR NV12 普通帧编码器**（原生 `obs_qsv11_hevc` 继续负责同卡纹理编码），不把 H.264、AV1、HDR/P010、同卡纹理路径放进首版？
   - 是否在 UI 中暴露 **`LowPower (VDENC)` 开关**（对核显默认 `ON`，并允许切 `OFF`/`Auto` 用于画质与性能对比）？
3. **首版码率控制范围**：是否只需支持 `ICQ` + `CBR` + `VBR` + `CQP`（对齐官方基础参数），完全不引入 `ma3uk`/`Boost` 的几十项底层高级调参和 VPP 滤镜？
4. **OBS 33.0.3 Portable 测试环境放置位置**：是否允许在当前工作区下建立隔离目录（例如 `_sandbox/obs-portable/`）下载并解压官方 OBS 33.0.3 Portable ZIP 及所需构建依赖，全程不触碰系统安装目录与用户日常 OBS 配置？
5. **开源与仓库定位**：是否计划后续公开发布（若公开，建议明确采用 GPLv2 或 GPLv2+ 以符合 `libobs` 许可要求），还是先作为本机自用验证项目再决定？
