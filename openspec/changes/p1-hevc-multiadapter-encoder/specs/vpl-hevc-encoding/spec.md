# Spec Delta

## Purpose

定义独立多适配器 Intel QSV HEVC SDR NV12 普通帧编码器的行为契约，涵盖 OBS 对齐参数默认行为、`LowPower` 与前瞻协商、码流头与时间戳正确性、动态码流缓冲、进展感知故障处理及无泄漏资源生命周期。

## ADDED Requirements

### Requirement: Align generic encoder parameters and defaults with official OBS QSV
系统 SHALL 提供与官方 OBS `obs-qsv11` 一致的通用编码参数语义和默认值：`rate_control` 默认 `CBR`（支持 `CBR`/`VBR`/`CQP`/`ICQ`）、`bitrate=5000`、`max_bitrate=6000`、`cqp=23`、`icq_quality=23`、`target_usage="TU4"`（`TU1`–`TU7`）、`profile="main"`、`keyint_sec=0`（对应 240 帧 GOP）、`latency="normal"`（`ultra-low`/`low`/`normal`）、`bframes=3`（0–3）、`repeat_headers=false`。

#### Scenario: New encoder settings use official defaults
- **WHEN** 用户首次在 OBS 高级输出中选中本插件的 HEVC 编码器且未修改通用参数
- **THEN** 编码器默认值 MUST 与官方 `obs-qsv11` 保持一致（`CBR`, `5000 Kbps`, `TU4`, `main`, `keyint_sec=0`, `latency=normal`, `bframes=3`），且属性面板按码率控制模式动态显隐 `bitrate`/`max_bitrate`/`cqp`/`icq_quality`

#### Scenario: User configures ICQ recording workflow
- **WHEN** 用户选择 `rate_control="ICQ"` 并设置 `icq_quality=28`、`target_usage="TU4"`、`keyint_sec=2`、`bframes=2`
- **THEN** 编码器 MUST 以 HEVC Main Profile 8-bit NV12 启动并在 2560×1440@60 下产出有效可解码的 HEVC 码流

### Requirement: Support LowPower mode selection and runtime effective parameter verification
系统 SHALL 提供 `low_power` 选项（`auto` 默认 / `on` / `off`），UI 仅展示中性能力说明而不写死特定硬件型号规则；编码器初始化时 MUST 经运行时参数协商并回读最终生效参数，记录请求值与生效值。

#### Scenario: Auto mode selects VDENC when supported
- **WHEN** `low_power="auto"` 且目标设备支持固定功能低功耗编码（VDENC）
- **THEN** 编码器 SHALL 优先协商启用 `LowPower`（VDENC），并在日志中记录实际生效的 `LowPower`、`TargetUsage`、`AsyncDepth` 与 `LookAheadDepth`

#### Scenario: Driver overrides explicit LowPower request
- **WHEN** 用户显式设置 `low_power="off"` 或 `low_power="on"`，但目标 GPU 驱动在运行时协商阶段将其覆盖为另一模式
- **THEN** 编码器 SHALL 继续正常初始化并编码，同时在 OBS 日志中输出 `WARNING` 明确标示“请求值 vs 驱动实际生效值”

### Requirement: Safely negotiate LookAhead under CBR and VBR across GPU generations
系统 SHALL 在 `latency="low"` 或 `"normal"` 且码率控制为 `CBR`/`VBR` 时按运行时能力协商前瞻深度，并在目标设备不支持所请求前瞻组合时降级重试而非直接失败；`LookAheadDepth=0` MUST 按“使用驱动默认行为”记录，不得假定其等价于显式禁用前瞻。

#### Scenario: GPU rejects requested CBR lookahead depth
- **WHEN** 目标设备在 `CBR` + `LowPower` 下拒绝显式请求的 `LookAheadDepth`（如 `Init` 返回错误）
- **THEN** 编码器 SHALL 清除显式前瞻深度请求（置为 `0` 交由驱动默认）并重试初始化，回读实际生效的 `LookAheadDepth` 并打印 `WARNING`

### Requirement: Deliver valid HEVC Annex-B packets, headers, color VUI, and timestamps
系统 SHALL 正确提取 HEVC `VPS`/`SPS`/`PPS` 作为 OBS `extra_data`，写入与 OBS 视频配置一致的 SDR 色彩 VUI（Rec.709/601/sRGB 与 Partial/Full 范围），在开启 B 帧时输出正确的 PTS/DTS 重排时间戳与关键帧/参考优先级标记，并遵守 OBS 内部 `repeat_headers` 契约。

#### Scenario: Standard recording with B-frames and Hybrid MP4
- **WHEN** 在 `bframes=2`、`keyint_sec=2` 下通过 OBS 录制或 Replay Buffer 输出 `hybrid_mp4`
- **THEN** 输出码流 MUST 包含有效的 `VPS`/`SPS`/`PPS` extra_data、周期性 IDR 关键帧与正确的 PTS/DTS（允许 B 帧导致的 `DTS <= PTS` 重排），且成片可被标准 HEVC 解码器完整无错解码

#### Scenario: Muxer enables repeat_headers contract
- **WHEN** OBS 输出层（如 HLS/MPEG-TS/SRT 复用器）在编码器设置中将 `repeat_headers` 设为 `true`
- **THEN** 编码器 MUST 启用参数集重复并保证每个关键帧均携带解码所需的参数集（`VPS`/`SPS`/`PPS`）

### Requirement: Size and dynamically grow bitstream buffers safely
系统 SHALL 基于运行时回读的 `BufferSizeInKB` 与 `BRCParamMultiplier` 计算初始码流缓冲容量，并在编码返回缓冲区不足时按需动态扩容重试，不因硬编码过小上限导致高复杂度帧失败。

#### Scenario: Complex frame exceeds initial bitstream buffer size
- **WHEN** 单帧编码返回 `MFX_ERR_NOT_ENOUGH_BUFFER`
- **THEN** 编码器 SHALL 动态扩展对应任务槽的码流缓冲区容量并重试提交，而非直接报错中断输出

### Requirement: Handle async backpressure and fatal device errors with progress-aware timeout
系统 SHALL 区分正常异步缓冲、可恢复缓冲不足、暂时设备繁忙与真正硬件故障，采用基于真实推进的 60 秒初始超时预算保护长期 Replay Buffer，且 MUST NOT 在编码回调中执行静默换卡或隐式重建会话。

#### Scenario: Normal async warmup returns without error
- **WHEN** 编码启动初期或 B 帧重排期间硬件返回 `MFX_ERR_MORE_DATA`
- **THEN** `encode` 回调 MUST 返回 `true` 且设置 `*received_packet = false`

#### Scenario: Transient device busy resolves within budget
- **WHEN** 编码遇到暂时性 `MFX_WRN_DEVICE_BUSY`
- **THEN** 编码器 SHALL 在已有待同步异步任务时优先同步释放管线槽位，并按真实推进追踪 60 秒超时预算；在预算内恢复后继续正常输出，不中断 Replay Buffer

#### Scenario: Unrecoverable hardware fault or sustained stall terminates cleanly
- **WHEN** 硬件返回不可恢复错误（如设备丢失/设备失败）或持续无进展超过 60 秒预算
- **THEN** 编码器 MUST 记录完整错误状态与设备标识、设置 OBS 编码器错误消息并返回 `false`，由 OBS 输出层干净停止，避免进程永久挂死

### Requirement: Maintain leak-free resource lifecycle across repeated start/stop cycles
系统 SHALL 保证编码器在正常停止、保存回放后重启及异常销毁时按正确顺序排空并释放所有实例资源，在多次连续启停循环中不得产生持续性的 OS 句柄、线程或私有内存泄漏。

#### Scenario: Repeated replay buffer restart soak
- **WHEN** 编码器在单个 OBS 进程内经历连续 50 次以上创建、编码与销毁循环
- **THEN** 每次销毁后实例关联的编码任务、会话与图形设备 MUST 完全释放，进程句柄数、线程数与静置后私有内存保持平稳无持续线性增长
