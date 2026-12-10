# vpl-hevc-encoding Specification

## Purpose

定义独立多适配器 Intel QSV HEVC SDR NV12 普通帧编码器的行为契约，涵盖 OBS 对齐参数默认行为、`LowPower` 与前瞻有界协商、码流头与时间戳正确性、动态码流缓冲、OBS 原生停止与异常清理契约及无泄漏生命周期。

## Requirements

### Requirement: Align generic encoder parameters and defaults with official OBS QSV
系统 SHALL 提供与官方 OBS `obs-qsv11` 一致的通用编码参数语义和默认值：`rate_control` 默认 `CBR`（支持 `CBR`/`VBR`/`CQP`/`ICQ`）、`bitrate=5000`、`max_bitrate=6000`、`cqp=23`、`icq_quality=23`、`target_usage="TU4"`（`TU1`–`TU7`）、`profile="main"`、`keyint_sec=0`（对应 240 帧 GOP）、`latency="normal"`（`ultra-low`/`low`/`normal`）、`bframes=3`（0–3）、`repeat_headers=false`。

#### Scenario: New encoder settings use official defaults
- **WHEN** 用户首次在 OBS 高级输出中选中本插件的 HEVC 编码器且未修改通用参数
- **THEN** 编码器默认值 MUST 与官方 `obs-qsv11` 保持一致（`CBR`, `5000 Kbps`, `TU4`, `main`, `keyint_sec=0`, `latency=normal`, `bframes=3`），且属性面板按码率控制模式动态显隐 `bitrate`/`max_bitrate`/`cqp`/`icq_quality`

#### Scenario: Support all four rate control modes on capable Intel GPUs
- **WHEN** 用户分别选用 `CBR`、`VBR`、`CQP` 或 `ICQ`（如 `ICQ=28`, `TU4`, `keyint_sec=2`, `bframes=2`）在可用 Intel GPU 上编码 HEVC SDR NV12
- **THEN** 编码器 MUST 均能以独立硬件加速启动并产出可独立解码的有效 HEVC 码流

### Requirement: Support LowPower selection and strict hardware parameter negotiation
系统 SHALL 提供 `low_power` 选项（`auto` 默认 / `on` / `off`），UI 仅展示中性说明；初始化时 MUST 经 `Query -> Init -> GetVideoParam` 核对实际生效参数，拒绝非预期改变核心编码契约（Codec、码率控制、格式、分辨率）或降级为软件/部分加速的结果。

#### Scenario: Auto mode negotiates VDENC with bounded fallback
- **WHEN** `low_power="auto"` 且目标设备支持固定功能低功耗编码（VDENC）
- **THEN** 编码器 SHALL 优先请求 `LowPower=ON`，仅在配置不支持类错误时按清晰状态关闭/重试回退至驱动默认，并在日志中记录实际生效的 `LowPower`、`TargetUsage`、`AsyncDepth` 与 `LookAheadDepth`

#### Scenario: Driver overrides explicit LowPower request
- **WHEN** 用户显式设置 `low_power="off"` 或 `low_power="on"`，但目标 GPU 驱动在参数协商阶段将其覆盖为另一模式（且仍为独立硬件加速）
- **THEN** 编码器 SHALL 继续正常编码，同时在 OBS 日志中输出 `WARNING` 明确标示“请求值 vs 驱动实际生效值”

#### Scenario: Reject partial or software acceleration fallback
- **WHEN** 驱动协商返回部分加速（`MFX_WRN_PARTIAL_ACCELERATION`）或非预期篡改了 Codec、像素格式、分辨率或码率控制模式
- **THEN** 编码器初始化 MUST 失败并记录清晰错误，不得静默接受非预期配置继续编码

### Requirement: Safely negotiate LookAhead under CBR and VBR across GPU generations
系统 SHALL 在 `latency="low"` 或 `"normal"` 且码率控制为 `CBR`/`VBR` 时按运行时能力协商前瞻深度，仅在配置不支持类错误时将显式前瞻请求清零（`LookAheadDepth=0`，语义为“交由驱动默认”）后有界重试，并回读记录最终生效值。

#### Scenario: GPU rejects requested CBR lookahead depth
- **WHEN** 目标设备在 `CBR`/`VBR` + `LowPower` 下因参数配置拒绝显式请求的 `LookAheadDepth`
- **THEN** 编码器 SHALL 在确保前次初始化状态已清理后将 `LookAheadDepth` 置 `0` 重试，回读并记录实际生效的 `LookAheadDepth` 与 `WARNING`

### Requirement: Deliver valid HEVC Annex-B packets, headers, color VUI, and timestamps
系统 SHALL 正确提取 HEVC `VPS`/`SPS`/`PPS` 作为 OBS `extra_data`，写入与 OBS 色彩空间/范围一致的 SDR VUI，按实际编码器分辨率、源平面 `linesize` 与有效时间基准（含 `frame_rate_divisor` 与非整数帧率）输出单调解码序 DTS 与原帧一一对应的 PTS，并遵守创建期 `repeat_headers` 契约。

#### Scenario: Non-integer FPS, B-frame reordering, and scaled output
- **WHEN** 在 `bframes` 为 `0`/`2`/`3`、非整数帧率（如 `59.94 fps`）或 OBS 缩放输出下进行录制或回放
- **THEN** 输出码流 MUST 包含有效的 `VPS`/`SPS`/`PPS`、`DataOffset`/`DataLength` 准确切片、严格单调递增的解码序 DTS、与输入帧无重复缺失对应的 PTS（允许 B 帧负初始 DTS），且成片可独立无错解码

#### Scenario: Muxer enables repeat_headers contract before encoder creation
- **WHEN** 正常录制/回放保持 `repeat_headers=false` 或 OBS 输出层在编码器创建前将 `repeat_headers` 设为 `true` 且编码跨越至少 2–3 个 GOP
- **THEN** 编码器 MUST 无条件设置 `IdrInterval=1` 保证周期性 IDR 关键帧；当 `repeat_headers=true` 时启用参数集重复并逐一检查每个 IDR 是否缺失 `VPS`/`SPS`/`PPS`，仅补齐缺失的参数集（保持 `AUD -> VPS -> SPS -> PPS` 顺序且不重复已有参数集），使解码器可从第 2/3 个 IDR 独立起播解码

### Requirement: Separate steady-state delivery, standalone EOS drain, and OBS stop semantics
系统 SHALL 遵循 OBS 原生编码器接口契约：单次 `encode` 回调必须接收当次输入帧（或明确报错返回 `false`）并交付至多 1 个拥有独立有效生命周期的输出包；持续编码期间通过有界 FIFO 队列保证不丢弃已完成包，不声称在 OBS `void destroy` 中向输出交付尾部未吐出包。

#### Scenario: Steady-state encoding delivers queued packets without skipping input
- **WHEN** 某次 `encode` 回调期间硬件先完成前序异步包或本次提交返回 `MFX_ERR_MORE_DATA`，但内部有界待发队列已有已完成包
- **THEN** 编码器 MUST 照常接收当次输入帧（不得为吐队列跳过输入）并返回队首包，且包数据指针在 OBS 消费完成前保持有效；仅在无任何可交付包时返回 `true` 且 `*received_packet = false`

#### Scenario: Standalone backend EOS drain vs OBS native destroy stop
- **WHEN** 独立后端测试显式触发 EOS 排空，或 OBS 正常停止录制/回放断开输入后调用 `destroy`
- **THEN** 独立后端 EOS MUST 完整排空输出全部缓冲帧；OBS `destroy` MUST 干净排空并释放所有 VPL 与 D3D11 资源（与原生 `obs-qsv11` 停止语义一致，不修改 `libobs` 也不声称由 `destroy` 发送尾包）

### Requirement: Size and dynamically grow bitstream buffers safely
系统 SHALL 基于运行时回读的 `BufferSizeInKB` 与 `BRCParamMultiplier` 计算初始码流缓冲容量，仅在输入未被接收且对应任务槽未处于在途执行状态时按需扩容重试，并校验整数范围与内存分配结果。

#### Scenario: Complex frame exceeds idle slot bitstream buffer size
- **WHEN** 单帧提交返回 `MFX_ERR_NOT_ENOUGH_BUFFER` 且未产生在途同步点
- **THEN** 编码器 SHALL 安全倍增该空闲任务槽的码流缓冲区容量（校验 `mfxU32` 上界与分配成功）并重试提交，绝不覆盖或扩容仍处于在途执行状态的任务槽

### Requirement: Handle async backpressure and fatal device errors with progress-aware timeout
系统 SHALL 统一处理 VPL 状态码、同步点与输入是否被接受的语义，使用剩余无进展 60 秒等待预算（`MFX_WRN_IN_EXECUTION` 不计为进展），且在不可恢复故障或超时后立即标记故障态以避免销毁阶段再次长时间阻塞。

#### Scenario: Transient device busy resolves within remaining no-progress budget
- **WHEN** 提交帧遇到 `MFX_WRN_DEVICE_BUSY`（输入未被接受）
- **THEN** 编码器 SHALL 按 VPL 规范优先处理返回或队首最旧同步点以推进管线，无在途同步点时才短暂等待并重试；整个等待共享单次剩余 60 秒无进展预算，在预算内恢复后继续正常编码

#### Scenario: Fatal device error or timeout fails cleanly without secondary hang
- **WHEN** 遇到 `MFX_ERR_DEVICE_LOST`、`MFX_ERR_DEVICE_FAILED`、`MFX_ERR_ABORTED`、表面映射/分配失败或 60 秒无进展预算耗尽
- **THEN** 编码器 MUST 标记实例故障态、记录完整状态码与设备标识、设置 `obs_encoder_set_last_error()` 并直接返回 `false`（不在回调内停止 OBS 输出、不隐式重建、不换卡）；后续 `destroy` MUST 跳过多余 EOS 排空与二次 60 秒等待直接按安全顺序关闭释放（同时明确 OBS 收到编码失败后会清空未保存的 Replay Buffer）

### Requirement: Maintain leak-free resource lifecycle across repeated start/stop cycles
系统 SHALL 保证正常停止（含 OBS `NO-DRAIN` 销毁）、部分初始化失败及异常销毁均通过 RAII 安全释放每实例资源，在独立后端压测中句柄增量归零且等时静置私有内存无持续线性增长（允许驱动/堆的有限缓存与延迟回收，不要求每次瞬时采样精确回到初值），在真实单 OBS 进程连续启停循环中本插件相对纯净官方 OBS 33.0.3 基线不产生持续性的额外句柄、存活线程或静置私有内存泄漏。

#### Scenario: Repeated real OBS replay buffer start/stop soak
- **WHEN** 在单个隔离 Portable OBS 33.0.3 进程中连续执行不少于 50 次实际编码/回放启停与保存重启循环，并与未加载本插件的纯净官方 OBS 33.0.3 在同条件下对照
- **THEN** 暖机完成后及等时静置观测（`+15s`）下，本插件相对纯净官方 OBS 33.0.3 基线 MUST 未检测到持续性额外句柄增长（注：纯净官方 OBS 33.0.3 上游 `libobs/obs-output.c` `end_data_capture_thread` 在每次停止输出时会自带约 `+2 handles/cycle` 即 `+1 Event + +1 Thread` 基线，验收应区分上游 OBS 基线与插件自身增量而非将整进程基线误标为平稳），存活线程数与静置私有内存 MUST 无持续线性增长，独立后端 `NO-DRAIN`/`WITH-DRAIN` 及部分初始化失败路径句柄增量 MUST 为 `0` 且延长等时静置下无持续内存泄漏，重启后首个关键帧及音画同步正常

### Requirement: Validate active numeric settings and packet timestamps
The encoder SHALL validate active numeric settings before narrowing, preserve inactive settings compatibility, and reject output carrying MFX_TIMESTAMP_UNKNOWN in either timestamp.

#### Scenario: Invalid active setting or missing timestamp
- **WHEN** an active CBR/VBR bitrate is outside 50–200000 Kbps or a synchronized packet lacks PTS or DTS
- **THEN** the encoder SHALL report a failure without returning fabricated output. Valid high bitrates SHALL use a nonzero BRC multiplier and valid negative reorder DTS SHALL be preserved.

