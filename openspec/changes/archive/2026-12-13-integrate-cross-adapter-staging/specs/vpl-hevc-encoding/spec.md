## MODIFIED Requirements

### Requirement: Separate steady-state delivery, standalone EOS drain, and OBS stop semantics
系统 SHALL 在一次成功的 OBS 输入回调中接收当次输入并交付至多一个具备独立有效生命周期的包。接收入跨卡源槽的帧可在下一次回调提交给 VPL。持续编码期间 MUST 保持输入 PTS 及有界 FIFO 内的已完成包；失败回调返回 false。OBS destroy 只负责回收资源。

#### Scenario: Steady-state encoding delivers queued packets without skipping input
- **WHEN** 硬件先完成前序异步任务，或提交返回 `MFX_ERR_MORE_DATA`，而待发队列已有已完成包
- **THEN** 成功的回调 MUST 接收当次输入并交付队首包，其数据在 OBS 消费前有效；无可交付包时返回成功并置 `received_packet=false`

#### Scenario: Standalone backend EOS drain vs OBS native destroy stop
- **WHEN** 独立后端显式触发 EOS，或 OBS 在最后一个共享输出停止后销毁实例
- **THEN** 独立 EOS MUST 排空已提交数据并交付尾包；OBS destroy MUST 回收全部 VPL 与 D3D 资源，分别记录尚在源槽的输入和已受理未交付的帧，两者都不得进入新实例或由 destroy 尝试补交；fatal 沿既有错误清理契约处理
