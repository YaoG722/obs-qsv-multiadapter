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
系统 SHALL 仅注册普通帧视频编码器接口（不声明 `OBS_ENCODER_CAP_PASS_TEXTURE` 与 `OBS_ENCODER_CAP_DYN_BITRATE`），通过 `get_video_info` 显式请求 `NV12` 使 `libobs` 自动完成 SDR 格式转换，并在 P1 明确拒绝 10-bit/16-bit 或 HDR 色彩空间输入。

#### Scenario: Convert SDR source formats via libobs while rejecting unsupported HDR/high-bit-depth in P1
- **WHEN** OBS 视频格式为 8-bit SDR（如 `NV12`、`I420`、`BGRA`）时启动编码器，或设为 `P010`/`I010`/`P216`/`P416` 或 `Rec. 2100 PQ/HLG` 时尝试启动 P1 编码器
- **THEN** 8-bit SDR 输入 SHALL 通过 `get_video_info` 协商为 `NV12` 正常编码；10-bit/16-bit 或 HDR 输入 MUST 在初始化前清晰拦截并通过 `obs_encoder_set_last_error()` 告知当前 P1 仅支持 8-bit SDR NV12

#### Scenario: Separate verification for Recording, Replay Buffer, and shared-encoder concurrency
- **WHEN** 在隔离 Portable OBS 中分别运行文件录制（`mp4_output` Hybrid MP4）、独立回放缓冲（`replay_buffer` 多音轨）以及“录制 + 回放共享同一 `obs_qsv_ma_hevc` 实例并先停止其中一方”
- **THEN** 文件录制与回放保存 MUST 各自产出可独立解码、音画同步的有效视频文件，且共享编码器场景下停止一方不得破坏另一方持续输出

### Requirement: Build and verify strictly in isolated sandbox environment
系统 SHALL 支持独立 CMake 构建（静态链接固定版本 `intel/libvpl`，仅依赖 OBS 33 公开导出符号与 Windows 系统库，校验 DLL 导出/导入表、locale 与 CRT 依赖），且所有集成测试 MUST 在工作区 `_sandbox/` 隔离 Portable OBS 环境中执行，不修改宿主日常 OBS 安装与用户配置。

#### Scenario: Standalone DLL deploys to Portable OBS 33 plugin layout
- **WHEN** 构建产物部署至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/` 目录（含 `obs-qsv-multiadapter.dll` 与 `data/locale/`）
- **THEN** Portable OBS 33.0.3 SHALL 直接加载并运行该插件，无需额外外部 VPL DLL 或修改宿主日常 OBS 目录

