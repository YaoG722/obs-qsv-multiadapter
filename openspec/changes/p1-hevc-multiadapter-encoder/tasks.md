# Tasks

## 1. 隔离构建与 OBS 33.0.3 Portable 沙箱准备

- [ ] 1.1 在 `_sandbox/obs-portable/` 部署官方 OBS Studio `33.0.3` Portable ZIP，并准备与 OBS `33.0.3` 对齐的 `libobs` 头文件及导入库（`obs.lib`），确认 Portable OBS 可独立启动且不读取 `%APPDATA%\obs-studio`
- [ ] 1.2 创建根 `CMakeLists.txt`（独立构建 `obs-qsv-multiadapter.dll`，静态链接 `intel/libvpl` 2.x，仅动态链接 `obs.lib` 与 Windows 系统库）及最小骨架文件，验证 CMake + Ninja + MSVC 可干净编译出 DLL 且 `dumpbin /IMPORTS` 无非公开 `libobs` 或外部 VPL DLL 依赖

## 2. 模块级 VPL 运行时与物理适配器三层解析 (`adapter-selection`)

- [ ] 2.1 实现 `src/vpl-runtime.hpp/.cpp`：单模块级固定过滤 `mfxLoader`（`HARDWARE + 0x8086 + VIA_D3D11`，初始化后永不修改过滤条件）、互斥锁保护的 `CreateSession(implIdx)`、基于 `mfxExtendedDeviceId.DeviceLUID` 与 DXGI 的交叉发现（过滤软件适配器与无 VPL 实现的 IDD 虚拟副本）及持久化键（`pci:<vendor>:<device>:<subsys>@<domain>:<bus>:<dev>.<fn>`）
- [ ] 2.2 实现三层确定性设备解析逻辑（Tier 1 精确匹配 -> Tier 2 PCI 漂移唯一同型号重匹配并记 `WARNING` -> Tier 3 歧义或缺失直接返回错误原因）及非 OBS 渲染卡默认预选策略，并编写独立单元测试验证精确匹配、PCI 漂移唯一重匹配、双同型号卡歧义拒绝、设备缺失拒绝和不支持 Codec 拒绝全部通过
- [ ] 2.3 在本机双卡环境运行适配器发现冒烟测试，验证枚举仅返回 Arc B580 与 UHD 770 两张物理卡（自动排除 `GameViewer` IDD 副本与 Basic Render Driver）且在 B580 渲染场景下默认预选 UHD 770

## 3. 现代 VPL 2.x HEVC 编码后端 (`vpl-hevc-encoding`)

- [ ] 3.1 实现 `src/vpl-encoder.hpp/.cpp` 核心会话与生命周期管理：每实例独立创建 `ID3D11Device` / `ID3D11DeviceContext`（`D3D11_CREATE_DEVICE_VIDEO_SUPPORT` + `SetMultithreadProtected(TRUE)`）、反向校验 D3D11 适配器 LUID 一致性、`MFXVideoCORE_SetHandle`、以及严格逆序销毁（Drain -> `MFXVideoENCODE_Close` -> `MFXClose` -> 释放 D3D11），并通过 25 轮以上重复启停测试验证句柄与静置内存无持续增长
- [ ] 3.2 实现 HEVC SDR NV12 编码参数配置与协商：`CBR`/`VBR`/`CQP`/`ICQ`、`TU1`–`TU7`、`keyint_sec`（`0`->240）、`bframes`（含 `MFX_B_REF_PYRAMID`）、`low_power`（`auto`/`on`/`off`）、`latency`（`CBR`/`VBR` 下 LookAhead 失败时置 `0` 重试）、SDR 色彩 VUI、`repeat_headers`（`IdrInterval=1` + `RepeatPPS=ON` + IDR 头注入兜底）及 `Query -> Init -> GetVideoParam` 生效参数日志
- [ ] 3.3 实现 `MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map(MFX_MAP_WRITE)` / `Unmap` / `Release` 逐行 NV12 拷贝、按 `BufferSizeInKB * 1000 * max(1, BRCParamMultiplier)` 初始化并支持 `MFX_ERR_NOT_ENOUGH_BUFFER` 动态扩容的 FIFO 任务环、无丢包待发包队列、90 kHz PTS/DTS 换算、VPS/SPS/PPS 提取，以及基于真实进展的 60 秒 `DEVICE_BUSY`/`SyncOperation` 超时与错误状态映射；编写单元测试验证时间戳换算、缓冲扩容计算、IDR 头注入与超时预算逻辑

## 4. OBS 33 插件集成与隔离端到端验证 (`obs-plugin-integration`)

- [ ] 4.1 实现 `src/plugin-main.cpp`、`src/obs-hevc-encoder.cpp` 及 `data/locale/{en-US,zh-CN}.ini`：注册唯一编码器 `obs_qsv_ma_hevc`（不声明 `OBS_ENCODER_CAP_PASS_TEXTURE` 与 `OBS_ENCODER_CAP_DYN_BITRATE`）、对齐官方 `obs-qsv11` 通用默认值并暴露设备选择与中性说明的 `low_power` 选项、拦截 P1 不支持的 10-bit/16-bit/HDR 输入并返回清晰 `obs_encoder_set_last_error()`
- [ ] 4.2 将构建产物部署至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/`，在 HAGS 开启条件下启动 Portable OBS 33.0.3，验证与官方 `obs-qsv11` 同时加载共存、OBS 正常退出无崩溃且模块卸载日志干净
- [ ] 4.3 在 Portable OBS 33.0.3 中完成端到端集成验证（B580 渲染 + UHD 770 VDENC 编码，2560×1440@60 NV12 HEVC ICQ/CBR，4 音轨 `hybrid_mp4` 录制与 Replay Buffer 保存/多次重启），用解码/容器检查确认成片音画同步、PTS/DTS 正常、0 编码跳帧，并验证选定设备不可用时清晰报错不静默换卡

## Workflow follow-up

- 在完成全部 P1 任务并验证通过后，按需决定是否直接在同一分支或后续变更中推进 P1.5（P010/HDR10、ROI、AVC/AV1），以及完成 OpenSpec 归档后再经用户确认 Squash Merge 至 `main`。
