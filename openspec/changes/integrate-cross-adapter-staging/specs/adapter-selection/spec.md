## MODIFIED Requirements

### Requirement: Explicit device list, initial default preselection, and persistence separation
系统 SHALL 在属性中显式列出所有支持目标 Codec 的物理 Intel GPU（含名称、独显/核显类型与 PCI 地址），不提供模糊 `Auto`；同时 MUST 区分“无已保存用户值”与“已有已保存设备键”，不得让 UI 回调或默认值覆盖已保存的无效设备键。

#### Scenario: Initial preselection when no user value is saved
- **WHEN** raw 编码器设置中尚无已保存的用户设备键，且能通过当前 OBS 视频配置识别渲染 GPU LUID（且存在另一张支持目标 Codec 的 Intel GPU）
- **THEN** 系统 SHALL 默认预选首个非 OBS 渲染 GPU 的可用 Intel 设备；若视频尚未初始化或无法可靠识别渲染 LUID，则按可解释的确定性顺序（优先非独显/首个可用卡）预选并在日志中说明

#### Scenario: Initial texture selection before and after video initialization
- **WHEN** texture 编码器没有已保存的设备键，用户打开属性或开始编码
- **THEN** 系统 SHALL 优先预选支持 HEVC 的 OBS 渲染卡；若尚无可识别且支持的渲染卡，属性回调 MUST 避免将另一张设备自动写成用户选择。没有显式选择且无法确定可用渲染卡时启动 MUST 清晰失败

#### Scenario: Explicit texture device overrides the initial preselection
- **WHEN** 用户已保存支持的跨卡设备键，而 OBS 正在另一张可识别的卡上渲染
- **THEN** 系统 MUST 按持久化身份解析用户设备，并按 texture 能力决定跨卡交付或明确失败，不得因初次预选规则改写选择

#### Scenario: Persisting selection into profile configuration
- **WHEN** 用户在 OBS 输出设置中保存编码器配置（即便首次打开属性未手动切换预选项）
- **THEN** 实际选中的具体硬件持久化键 MUST 写入配置，重启后不再依赖动态默认推断

#### Scenario: Preserve unavailable saved device key in UI
- **WHEN** 配置中已保存某设备键，但该物理设备当前不可用或已拔除
- **THEN** 属性下拉列表 MUST 保留该已保存键并清晰标记为不可用状态，且 UI 属性回调与默认值 MUST NOT 静默将其改写为其他 GPU
