# Spec Delta

## Purpose

定义本插件作为独立 OBS Studio 33+ Windows x64 模块的集成边界、与官方 `obs-qsv11` 的隔离共存契约以及在隔离测试环境中的打包与加载规范。

## ADDED Requirements

### Requirement: Coexist cleanly with official obs-qsv11 under OBS Studio 33+
系统 SHALL 以独立模块身份加载至 OBS Studio 33+（Windows x64），使用全局唯一的模块名、编码器 ID（如 `obs_qsv_ma_hevc`）、本地化命名空间与日志前缀，且 MUST NOT 覆盖、替换或干扰官方 `obs-qsv11` 插件及任何 `libobs` 核心文件。

#### Scenario: Both official obs-qsv11 and standalone plugin load simultaneously
- **WHEN** 本插件按 OBS 33 插件布局安装至隔离 Portable OBS 33.0.3 环境并启动 OBS
- **THEN** OBS 日志 MUST 显示官方 `obs-qsv11` 与本插件同时成功加载，高级输出视频编码器列表中同时出现官方 QuickSync 编码器与本插件的独立 HEVC 编码器，且二者可独立使用

#### Scenario: Module unloads cleanly on OBS shutdown
- **WHEN** OBS 正常退出并卸载所有模块
- **THEN** 本插件 MUST 在模块卸载阶段释放所有模块级共享资源，不发生崩溃或悬挂线程

### Requirement: Expose raw-frame video encoder contract without unsafe dynamic reset
系统 SHALL 仅注册普通帧视频编码器接口（不声明 `OBS_ENCODER_CAP_PASS_TEXTURE`），并在 P1/v1 中明确不声明运行时动态改码率能力（`OBS_ENCODER_CAP_DYN_BITRATE`），通过 OBS 原生帧传递机制接收 `NV12` 画面，完整保留 OBS 原生捕获、多音轨与 Replay Buffer 工作流。

#### Scenario: Cross-adapter Replay Buffer with Game Capture and multi-track audio
- **WHEN** OBS 在独立显卡上运行 Game Capture 捕获画面，高级输出选用本插件 HEVC 编码器并绑定核显进行多音轨 `hybrid_mp4` Replay Buffer
- **THEN** OBS SHALL 通过普通帧回调交付 NV12 帧至核显编码器，正常维护回放缓冲并成功保存包含全部音轨的可播放视频文件

#### Scenario: Reject unsupported input pixel formats cleanly in P1
- **WHEN** P1 阶段用户将 OBS 视频格式设为 10-bit/16-bit 或 HDR 色彩空间并尝试启动仅支持 SDR NV12 的 P1 编码器
- **THEN** 编码器 MUST 在初始化前清晰拦截并通过 OBS 错误消息告知当前版本仅支持 8-bit SDR NV12，不输出花屏或错误色彩的码流

### Requirement: Build and verify strictly in isolated sandbox environment
系统 SHALL 支持独立 CMake 构建（静态链接 `libvpl`，仅依赖 OBS 33 公开导出符号与 Windows 系统库，不要求构建完整 OBS 源码树），且所有集成测试 MUST 在工作区 `_sandbox/` 隔离 Portable OBS 环境中执行，不修改宿主日常 OBS 安装与用户配置。

#### Scenario: Standalone DLL deploys to Portable OBS 33 plugin layout
- **WHEN** 构建产物部署至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/` 目录（含 `obs-qsv-multiadapter.dll` 与 `data/locale/`）
- **THEN** Portable OBS 33.0.3 SHALL 无需额外外部运行时 DLL（系统已安装 Intel 显卡驱动除外）即可直接加载并运行该插件
