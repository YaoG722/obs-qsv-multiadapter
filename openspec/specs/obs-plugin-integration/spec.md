# obs-plugin-integration Specification

## Purpose

定义本插件作为独立 OBS Studio 33+ Windows x64 模块的集成边界、与官方 `obs-qsv11` 的隔离共存（含同进程并发编码）契约、输入像素格式协商边界以及在隔离测试环境中的分离验收规范。

## Requirements

### Requirement: Coexist cleanly with official obs-qsv11 under OBS Studio 33+
系统 SHALL 以独立模块身份加载至 OBS Studio 33+（Windows x64），使用全局唯一的模块名、编码器 ID（`obs_qsv_ma_hevc`）、本地化命名空间与日志前缀，不得覆盖或干扰官方 `obs-qsv11` 及 `libobs`，且支持在同一 OBS 进程中与官方 `obs-qsv11` 同时打开编码并各自干净释放。

#### Scenario: Both official obs-qsv11 and standalone plugin load and encode concurrently
- **WHEN** 本插件按 OBS 33 插件布局安装至隔离 Portable OBS 33.0.3 环境，并在同一 OBS 进程中同时启动官方 `obs-qsv11` 编码器与本插件 `obs_qsv_ma_hevc` 编码器（例如分别绑定不同输出或编码实例）
- **THEN** 两个编码器 MUST 同时正常加载、产出有效码流并在停止及 OBS 退出时各自干净卸载，不产生崩溃、锁死或资源相互破坏

### Requirement: Expose raw-frame video encoder contract with explicit input format boundaries
系统 SHALL 保留 P1 普通帧视频编码器接口及其 8-bit SDR NV12 输入契约，并新增独立 OBS 编码器 ID 提供同卡 GPU NV12 纹理输入。纹理编码器 MUST 仅在 OBS 渲染适配器与显式选择的 VPL 编码适配器 LUID 相同时启动，不得静默改卡或将跨卡纹理误当作受支持输入。raw 入口 MUST 不声明 `OBS_ENCODER_CAP_PASS_TEXTURE`，两种入口 MUST 不声明 `OBS_ENCODER_CAP_DYN_BITRATE`。两种入口 SHALL 使用相同 HEVC 参数协商、设备绑定、异步编码及 packet 交付契约。

#### Scenario: Convert SDR source formats via libobs while rejecting unsupported HDR/high-bit-depth in P1
- **WHEN** OBS 视频格式为 8-bit SDR（如 `NV12`、`I420`、`BGRA`）时启动既有 raw encoder，或设为 `P010`/`I010`/`P216`/`P416` 或 `Rec. 2100 PQ/HLG` 时尝试启动任一 HEVC encoder
- **THEN** raw encoder 的 8-bit SDR 输入 SHALL 通过 `get_video_info` 协商为 `NV12`；纹理 encoder SHALL 只接收 OBS 转换后的 NV12 8-bit SDR texture；10-bit/16-bit 或 HDR 输入 MUST 清晰失败并通过 `obs_encoder_set_last_error()` 告知仅支持 8-bit SDR NV12

#### Scenario: Separate verification for Recording, Replay Buffer, and shared-encoder concurrency
- **WHEN** 在隔离 Portable OBS 中分别运行文件录制（`mp4_output` Hybrid MP4）、独立回放缓冲（`replay_buffer` 多音轨）以及“录制 + 回放共享同一 raw 或 texture encoder 实例并先停止其中一方”
- **THEN** 文件录制与回放保存 MUST 各自产出可独立解码、音画同步的有效视频文件，且共享编码器场景下停止一方不得破坏另一方持续输出

#### Scenario: Preserve raw-frame encoder behavior
- **WHEN** 用户选中既有 `obs_qsv_ma_hevc` 编码器并输入 8-bit SDR 内容
- **THEN** 编码器 SHALL 继续通过 `encode` 普通帧回调协商 NV12 并正常编码；其 ID、属性及已验证的停止/回放行为保持兼容

#### Scenario: Encode an OBS NV12 texture on the selected render adapter
- **WHEN** 用户选中纹理 encoder，OBS 提供 NV12 GPU texture，且 OBS render adapter LUID 与保存设备对应的 VPL LUID 一致
- **THEN** OBS SHALL 通过 `encode_texture2` 交付纹理；插件 MUST 等待指定 keyed-mutex key、将纹理内容复制到 VPL 管理的内部 NV12 encode surface、按 OBS 契约释放下一个 key，并用原始 PTS 提交现有异步编码管线；输出 SHALL 连续、可解码且图像内容及帧序正确

#### Scenario: Reject texture input on a different render adapter
- **WHEN** 用户选中的 VPL 编码适配器 LUID 与 OBS render adapter LUID 不同，或输入共享纹理不满足 NV12/尺寸契约
- **THEN** 纹理 encoder MUST 在启动或对应回调中清晰失败并设置 OBS last error，不得静默改用另一编码设备、声称跨卡支持或产生错误帧；既有 raw encoder 仍可由用户单独选择

#### Scenario: Preserve texture ownership and keyed-mutex handoff on failures
- **WHEN** texture open、mutex acquisition、VPL surface acquisition、copy 或编码提交失败
- **THEN** 插件 MUST 只释放自己取得的 COM 引用；若已成功取得 keyed mutex，MUST 执行匹配的释放路径；不得释放借用的 VPL native handle，仅 ReleaseSync 成功后更新返回 key，超时或锁故障 MUST 清晰失败，且后续 destroy SHALL 使用现有安全清理语义

#### Scenario: Retain SDR and high-bit-depth boundaries
- **WHEN** 输入为 8-bit SDR 或 10-bit/16-bit、PQ/HLG 内容
- **THEN** 纹理 encoder SHALL 仅接受满足其 NV12 8-bit SDR 契约的 OBS 转换输出；不得将 HDR 元数据伪装为 SDR 或接受 P010/PQ/HLG 直通

#### Scenario: Verify isolated recording and replay lifecycle
- **WHEN** 在隔离 Portable OBS 中分别运行 Hybrid MP4 录制、Replay Buffer 保存/重启，以及共享编码器生命周期
- **THEN** 输出 MUST 可独立解码、音画同步，帧内容及次序正确；停止一项共享输出不得中断另一项；测试 MUST 核实实际选用纹理 encoder 与同卡设备绑定

### Requirement: Build and verify strictly in isolated sandbox environment
系统 SHALL 支持独立 CMake 构建（静态链接固定版本 `intel/libvpl`，仅依赖 OBS 33 公开导出符号与 Windows 系统库，校验 DLL 导出/导入表、locale 与 CRT 依赖），且所有集成测试 MUST 在工作区 `_sandbox/` 隔离 Portable OBS 环境中执行，不修改宿主日常 OBS 安装与用户配置。

#### Scenario: Standalone DLL deploys to Portable OBS 33 plugin layout
- **WHEN** 构建产物部署至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/` 目录（含 `obs-qsv-multiadapter.dll` 与 `data/locale/`）
- **THEN** Portable OBS 33.0.3 SHALL 直接加载并运行该插件，无需额外外部 VPL DLL 或修改宿主日常 OBS 目录
