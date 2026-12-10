# Proposal

## Why

在同时配备 Intel 独立显卡（如 Arc B580）与 Intel 核显（如 UHD 770）的 Windows 环境中，OBS Studio 33.0.3 官方 `obs-qsv11` 插件不支持用户显式指定独立的 Intel 编码 GPU，且在源码与本机实测中存在全局 D3D11/锁单例、每次启停泄漏 `mfxLoader`/`mfxSession`（上游 PR #13771）、IDD 虚拟显示器导致的适配器索引错位、`LowPower`（VDENC）未对 `< DG2` 核显开启导致独立 1440p60 测试仅 ~62 fps 等结构性限制。前期调研与**独立合成帧/会话生命周期硬件实验**（见 `docs/research/`）已验证：现代 Intel VPL 2.x 内部显存分配后端在 UHD 770 VDENC 上可达 208–221 fps 吞吐，且“常驻固定过滤 `mfxLoader` + 每实例独立 D3D11/Session”可在无编码帧的 20 轮启停会话测试中实现句柄 `+0` 与内存平稳。完整 OBS Game Capture / 录制 / Replay Buffer 端到端链路尚待本变更实施后在隔离 Portable OBS 33.0.3 环境中真实验证。

## What Changes

本变更完成 **P1 最小可用原型（核心架构按多 Codec 与 NV12/P010 可扩展方式组织，P1 先端到端交付并验证 HEVC SDR NV12 普通帧编码）**：

- 新增独立 Windows x64 OBS Studio 33+ 插件工程（`obs-qsv-multiadapter`，GPL-2.0-or-later），静态链接固定版本 `intel/libvpl` 2.x，与官方 `obs-qsv11` 完全隔离共存，不修改 `libobs`。
- 实现基于模块级固定过滤 `mfxLoader` 快照、`mfxExtendedDeviceId.DeviceLUID` 与 DXGI 交叉匹配的物理 Intel GPU 枚举、持久化硬件身份（`Vendor:Device:SubSys + PCI BDF`）及三层确定性解析（区分无保存用户值、精确匹配存在但不支持目标 Codec、PCI 漂移按去重物理 LUID 唯一同型号重匹配、歧义/缺失显式报错；绝不静默切换其他 GPU 型号）。
- 实现现代 VPL 2.x 内部显存分配编码后端（`MFX_IOPATTERN_IN_VIDEO_MEMORY` + `MFXMemory_GetSurfaceForEncode` + `FrameInterface->Map/Unmap/Release`），采用“单固定过滤模块级常驻 `mfxLoader` + 每编码器实例独立 `ID3D11Device`/`mfxSession`”生命周期，并明确区分正常持续编码、独立后端 EOS drain、OBS 原生 `destroy` 停止与不可恢复故障清理路径。
- 实现 `obs_qsv_ma_hevc` 普通帧 HEVC SDR NV12 编码器，通用参数默认值对齐官方 `obs-qsv11`（`CBR`、`TU4`、`keyint_sec=0`、`bframes=3`、`latency=normal`），新增 `low_power`（`auto`/`on`/`off`）并经 `Query -> Init -> GetVideoParam` 核对实际生效参数与硬编属性；支持创建期 `repeat_headers` 复用器契约、按 `BRCParamMultiplier` 计算并安全扩容的码流缓冲，以及面向长期 Replay Buffer 的 60 秒进展感知超时与故障处理。
- 明确暂不纳入 P1 的范围：
  - **P1.5（计划纳入 v1，待 P1 在 OBS Portable 跑通后增量补齐）**：HEVC P010/Main10 与 HDR10 元数据、ROI（`OBS_ENCODER_CAP_ROI`）、H.264（AVC）与 AV1（按卡能力门控）。
  - **v1 明确排除**：运行时动态改码率（`OBS_ENCODER_CAP_DYN_BITRATE` / `MFXVideoENCODE_Reset`，对应 OBS #14169 风险且非当前录制/回放主需求）、同卡纹理共享路径（`OBS_ENCODER_CAP_PASS_TEXTURE`，由官方 `obs-qsv11` 继续承担）、D3D12 跨卡零拷贝、VPP 滤镜、热插拔动态重建及非 Windows / 旧版 OBS (<33) 兼容层。

## Capabilities

### New Capabilities

- `adapter-selection`: 物理 Intel VPL 硬件适配器枚举（过滤软件适配器与无硬件编码实现的虚拟显示副本）、区分首次无值与已保存值的持久化硬件身份、三层确定性解析（含精确存在但不支持 Codec 拦截与按物理 LUID 消歧）及编码设备实际绑定核验。
- `vpl-hevc-encoding`: 基于 Intel VPL 2.x 内部显存分配的 HEVC SDR NV12 普通帧编码管线、与 OBS 原生停止契约一致的持续编码/有界队列/故障分离清理、参数与 `LowPower`/LookAhead 有界协商、创建期 `repeat_headers` 契约、码流头/时间戳重排、动态码流缓冲及进展感知异常处理。
- `obs-plugin-integration`: 独立 OBS Studio 33+ Windows x64 插件的模块注册、与官方 `obs-qsv11` 的隔离共存（含同进程双路并发验证）、严格输入格式边界以及在 `_sandbox/` 隔离 Portable OBS 环境中的录制与回放分离验收契约。

### Modified Capabilities

<!-- 项目首个正式变更，无既有主规范变更 -->

## Impact

- **新增代码与构建**：将在工作区新增 CMake 插件构建工程（`CMakeLists.txt`、`src/`、`data/locale/`）及单元测试/隔离验证脚本；依赖固定提交的 `_refs/libvpl`（MIT）与 `_sandbox/` 中的 OBS 33.0.3 SDK/Portable 运行环境（均不提交进 Git）。
- **外部接口与契约**：向 OBS 高级输出注册独立视频编码器 `obs_qsv_ma_hevc`，仅使用 `libobs` 公开编码器 API；不改动 `C:\Program Files\obs-studio`、`%APPDATA%\obs-studio` 或任何官方插件 DLL。
- **验证与风险影响**：本阶段仅完成 OpenSpec 正式规范与设计供审查；实施阶段需在隔离 Portable OBS 33.0.3 中分别验证文件录制（`mp4_output` Hybrid MP4）、回放缓冲（`replay_buffer` 多音轨与保存重启）、共享编码器并发及与官方 `obs-qsv11` 同进程双开编码，随后在 P3 通过真实游戏与 PresentMon/WPR 评估跨卡性能与画质收益。
