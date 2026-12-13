# obs-plugin-integration Specification

## Purpose

定义本插件作为独立 OBS Studio 33+ Windows x64 模块的集成边界、与官方 `obs-qsv11` 的隔离共存（含同进程并发编码）契约、输入像素格式协商边界以及在隔离测试环境中的分离验收规范。

## Requirements

### Requirement: Coexist cleanly with official obs-qsv11 under OBS Studio 33+
系统 SHALL 在 OBS Studio 33+ Windows x64 用独立模块、唯一的 `obs_qsv_ma_hevc_texture`、本地化命名空间与日志前缀提供插件 HEVC，支持与官方 `obs-qsv11` 同进程并发、分别停止和干净卸载。

#### Scenario: Both official obs-qsv11 and standalone plugin load and encode concurrently
- **WHEN** 在隔离 OBS 33.0.3 中使官方同卡 QSV 与本插件同时编码同一 NV12 GPU mix，并核实两者均使用纹理输入
- **THEN** 两个实例 MUST 按当次 key 完成交接，均交付有效包；停止其中一个后另一实例仍能编码，退出时各自释放资源

### Requirement: Build and verify strictly in isolated sandbox environment
系统 SHALL 支持独立 CMake 构建（静态链接固定版本 `intel/libvpl`，仅依赖 OBS 33 公开导出符号与 Windows 系统库，校验 DLL 导出/导入表、locale 与 CRT 依赖），且所有集成测试 MUST 在工作区 `_sandbox/` 隔离 Portable OBS 环境中执行，不修改宿主日常 OBS 安装与用户配置。

#### Scenario: Standalone DLL deploys to Portable OBS 33 plugin layout
- **WHEN** 构建产物部署至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/` 目录（含 `obs-qsv-multiadapter.dll` 与 `data/locale/`）
- **THEN** Portable OBS 33.0.3 SHALL 直接加载并运行该插件，无需额外外部 VPL DLL 或修改宿主日常 OBS 目录

### Requirement: Select the HEVC GPU through one OBS texture encoder
系统 SHALL 仅注册既有 `obs_qsv_ma_hevc_texture` 作为插件的 HEVC 入口，使用活动 NV12 GPU texture，支持显式同卡和受支持的跨卡组合，按公共 HEVC 参数、设备、时间戳及 packet 契约编码。该入口 MUST 声明 `OBS_ENCODER_CAP_PASS_TEXTURE`，不得声明 `OBS_ENCODER_CAP_DYN_BITRATE` 或 reroute 到普通帧。

#### Scenario: Select the existing texture ID
- **WHEN** 枚举插件 HEVC
- **THEN** 插件 MUST 只提供 texture ID，不注册旧 ID 的别名、不改写 profile。用户 SHALL 能显式选择 GPU 和质量、保存重开并通过正常录制与回放验证所选设备

#### Scenario: Reject output without an active NV12 texture
- **WHEN** 当前 encoder mix 无活动 NV12 GPU texture，或启用输出缩放而仅能在 CPU 上完成
- **THEN** 创建 MUST 明确失败并说明需要 NV12 GPU 纹理及兼容的缩放设置，禁止通过注册普通帧 consumer 继续

#### Scenario: Encode an OBS NV12 texture on the selected render adapter
- **WHEN** 用户选中纹理 encoder，OBS 提供 NV12 GPU texture，且 OBS render adapter LUID 与保存设备对应的 VPL LUID 一致
- **THEN** OBS SHALL 通过 `encode_texture2` 交付纹理；插件 MUST 等待指定 keyed-mutex key、将纹理内容复制到 VPL 管理的内部 NV12 encode surface、按 OBS 契约释放下一个 key，并用原始 PTS 提交现有异步编码管线；输出 SHALL 连续、可解码且图像内容及帧序正确

#### Scenario: Deliver supported cross-adapter NV12 on the explicit encoder GPU
- **WHEN** OBS 在已识别的源 GPU 上提供可安全交付的 8-bit SDR NV12 纹理，用户显式选择另一张可用的 HEVC GPU（首个验收组合为 B580 → UHD 770、2560×1440）
- **THEN** 插件 MUST 在所选设备上编码且只注册纹理输入，逐帧遵守 OBS key 交接；第一帧可成功且无包，延后提交的每帧 MUST 保有其可见 Y/UV 和原始 PTS，每次回调至多交付一个包

#### Scenario: Reject a cross-adapter combination without source access
- **WHEN** 用户选择跨卡编码，但当前源设备无法建立独立 reader 或该组合未通过所需的资源能力检查
- **THEN** 编码器 MUST 说明失败的源/目标及原因，保留原选择；允许用户在输出设置中修改选择

#### Scenario: Reject unsupported texture layout or source device
- **WHEN** 源 GPU 无法确定、无法打开其共享资源、目标不能安全接收该布局，或输入不满足 NV12/尺寸契约
- **THEN** 纹理 encoder MUST 在启动或相应回调中清晰失败，设置 OBS last error，保留用户选择；不得静默改卡、注册 raw 回调或向 VPL 提交未验证的像素

#### Scenario: Preserve a delayed input under backpressure or failure
- **WHEN** 上一帧仍占用源槽，或其提交后当前纹理的打开、同步或交接发生故障
- **THEN** 插件 MUST 保持未消费输入直至消费或明确失败，禁止覆写、伪造成功或重复提交；失败的回调不得向 OBS 交付本次 packet，返回 key MUST 反映最后一次成功交接

#### Scenario: Preserve texture ownership and keyed-mutex handoff on failures
- **WHEN** texture open、mutex acquisition、VPL surface acquisition、copy 或编码提交失败
- **THEN** 插件 MUST 只释放自己取得的 COM 引用；若已成功取得 keyed mutex，MUST 执行匹配的释放路径；不得释放借用的 VPL native handle，仅 ReleaseSync 成功后更新返回 key，超时或锁故障 MUST 清晰失败，且后续 destroy SHALL 使用现有安全清理语义

#### Scenario: Retain SDR and high-bit-depth boundaries
- **WHEN** 输入为 8-bit SDR 或 10-bit/16-bit、PQ/HLG 内容
- **THEN** 纹理 encoder SHALL 仅接受满足其 NV12 8-bit SDR 契约的 OBS 转换输出；不得将 HDR 元数据伪装为 SDR 或接受 P010/PQ/HLG 直通

#### Scenario: Verify isolated recording and replay lifecycle
- **WHEN** 在隔离 Portable OBS 中分别运行 Hybrid MP4 录制、Replay Buffer 保存/重启，以及共享编码器生命周期
- **THEN** 输出 MUST 可独立解码、音画同步，帧内容及次序正确；停止一项共享输出不得中断另一项；测试 MUST 核实实际选用纹理 encoder 及源/目标设备绑定

#### Scenario: Restart after a saved replay with the delayed texture encoder
- **WHEN** SAVED 后请求停止独占使用该实例的回放，收到 STOPPED 后再次启动并保存，或录制仍共享该实例
- **THEN** 新实例 MUST 从空状态开始，旧实例尚未提交的最后一个输入和已受理未交付的尾部均不得进入新文件；仍活动的共享录制 MUST 持续交付。隔离测试 SHALL 观察 STARTED 并验证各片段的 HEVC、四轨 AAC、时间戳及可解码性
