## MODIFIED Requirements

### Requirement: Expose raw-frame video encoder contract with explicit input format boundaries
系统 SHALL 保留 P1 普通帧视频编码器接口及其 8-bit SDR NV12 输入契约，通过既有独立 texture ID 提供同卡 GPU NV12 输入，并在受支持的跨卡组合上将 OBS 纹理的可见内容与原始时间戳交给已选编码 GPU。raw 入口 MUST 不声明 `OBS_ENCODER_CAP_PASS_TEXTURE`，两种入口 MUST 不声明 `OBS_ENCODER_CAP_DYN_BITRATE`。两种入口 SHALL 使用相同 HEVC 参数协商、设备绑定、异步编码及 packet 交付契约。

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

#### Scenario: Deliver supported cross-adapter NV12 on the explicit encoder GPU
- **WHEN** OBS 在 B580 上提供经验证布局的 2560×1440、8-bit SDR NV12 纹理，用户在既有 texture encoder 显式选择 UHD 770
- **THEN** 插件 MUST 在所选 UHD 上编码且只注册纹理输入，逐帧遵守 OBS key 交接；第一帧可成功且无包，延后提交的每帧 MUST 保有其可见 Y/UV 和原始 PTS，每次回调至多交付一个包

#### Scenario: Reject texture input on a different render adapter
- **WHEN** 用户选择跨卡编码，但当前源设备无法建立独立 reader 或该组合未通过所需的资源能力检查
- **THEN** 编码器 MUST 说明失败的源/目标及原因，保留原选择；启动失败后仍可由用户显式选择其他受支持入口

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
