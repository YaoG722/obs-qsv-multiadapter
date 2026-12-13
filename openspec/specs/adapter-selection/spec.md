# adapter-selection Specification

## Purpose

提供基于物理硬件身份的 Intel QSV 编码 GPU 发现、展示、持久化保存、启动时确定性解析与实际编码设备绑定核验能力，使多 GPU 环境下用户可显式选择目标编码设备，同时避免虚拟显示副本干扰、默认值漂移与静默换卡。

## Requirements

### Requirement: Discover physical Intel hardware adapters with codec capability
系统 SHALL 基于模块级固定过滤快照枚举具有有效 `LUIDValid`、有效 PCI 地址与 VPL 2.x 内部显存能力的物理 Intel 硬件 GPU，按物理 LUID 去重，并排除软件渲染适配器及无真实硬件编码实现的虚拟显示副本。

#### Scenario: Filter out virtual display duplicates and software adapters
- **WHEN** 主机同时存在物理 Intel 独显、物理 Intel 核显、IDD 虚拟显示产生的同名副本适配器以及 Microsoft Basic Render Driver
- **THEN** 可用设备列表 MUST 仅包含具有真实硬件编码实现的去重物理 Intel GPU，且不得重复列出虚拟显示副本或软件适配器

#### Scenario: Gate adapter visibility by target codec support
- **WHEN** 某物理 Intel GPU 硬件不支持当前编码器对应的目标 Codec（如核显不支持 AV1，但支持 HEVC）
- **THEN** 该设备 MUST 出现在其支持的编码器设备列表中，且 MUST NOT 出现在不支持的编码器设备列表中

### Requirement: Explicit device list, initial default preselection, and persistence separation
系统 SHALL 在属性中显式列出所有支持目标 Codec 的物理 Intel GPU（含名称、独显/核显类型与 PCI 地址），不提供模糊 `Auto`；同时 MUST 区分“无已保存用户值”与“已有已保存设备键”，不得让 UI 回调或默认值覆盖已保存的无效设备键。

#### Scenario: Initial preselection when no user value is saved
- **WHEN** texture 编码器没有已保存的设备键，用户打开属性或开始编码
- **THEN** 系统 SHALL 优先预选支持 HEVC 的 OBS 渲染卡；若尚无可识别且支持的渲染卡，属性回调 MUST 避免将另一张设备自动写成用户选择。没有显式选择且无法确定可用渲染卡时启动 MUST 清晰失败

#### Scenario: Explicit texture device overrides the initial preselection
- **WHEN** 用户已保存支持的跨卡设备键，而 OBS 正在另一张可识别的卡上渲染
- **THEN** 系统 MUST 按持久化身份解析用户设备，并按 texture 能力决定跨卡交付或明确失败，不得因初次预选规则改写选择

#### Scenario: Persisting selection into profile configuration
- **WHEN** 已有明确选择或已取得可用渲染卡的具体预选值，用户保存 OBS 输出设置（包括未手动切换该预选项）
- **THEN** 实际选中的具体硬件持久化键 MUST 写入配置，重启后不再依赖动态默认推断

#### Scenario: Preserve unavailable saved device key in UI
- **WHEN** 配置中已保存某设备键，但该物理设备当前不可用或已拔除
- **THEN** 属性下拉列表 MUST 保留该已保存键并清晰标记为不可用状态，且 UI 属性回调与默认值 MUST NOT 静默将其改写为其他 GPU

### Requirement: Persist stable hardware identity without relying on runtime LUID
系统 SHALL 使用独立于单次系统启动的硬件身份组合（`VendorID:DeviceID:SubSysID` 与 `PCI Domain:Bus:Device.Function`）持久化用户的设备选择，并 MUST NOT 将运行时易变的适配器 LUID 或裸枚举序号作为持久化键。

#### Scenario: Persist selection across system reboots
- **WHEN** 用户在 OBS 设置中选定某张物理 Intel GPU 并重启操作系统导致适配器 LUID 改变
- **THEN** 再次启动编码时系统 SHALL 通过持久化的硬件身份正确解析到同一物理 GPU

### Requirement: Three-tier deterministic device resolution without silent model fallback
系统 SHALL 在编码器初始化时按三层规则解析持久化设备标识，先核对精确硬件身份再判定 Codec 支持，并按去重后的物理 LUID 数量消歧，任何情况下 MUST NOT 静默切换至其他型号的 GPU。

#### Scenario: Tier 1 exact hardware and PCI match
- **WHEN** 当前枚举到的去重物理 Intel GPU 中存在与已保存 `VendorID:DeviceID:SubSysID` 及 PCI BDF 完全一致的设备，且该设备支持目标 Codec
- **THEN** 系统 SHALL 绑定该设备并继续初始化

#### Scenario: Exact hardware match lacks target codec fails without BDF re-match
- **WHEN** 已保存的精确 `VendorID:DeviceID:SubSysID` 与 PCI BDF 仍在系统中，但该设备不支持目标 Codec 或编码初始化失败
- **THEN** 系统 MUST 直接返回明确错误，绝不因先按 Codec 过滤而误触发 Tier 2 重匹配到其他物理卡

#### Scenario: Tier 2 unique physical model re-match after PCI address shift
- **WHEN** 已保存的精确 PCI BDF 未命中，但在按 Codec 过滤前按去重物理 LUID 统计，当前系统中仅唯一存在 1 张匹配已保存硬件型号（`VendorID:DeviceID:SubSysID`，无有效 SubSys 时为 `VendorID:DeviceID`）的物理 Intel GPU 且该卡支持目标 Codec
- **THEN** 系统 SHALL 重新匹配该唯一同型号设备并继续初始化，同时在 OBS 日志中记录 `WARNING` 说明旧/新 PCI 地址变更

#### Scenario: Tier 3 ambiguous or missing device fails explicitly
- **WHEN** 精确 PCI BDF 未命中且去重物理 LUID 中存在多张同型号 GPU（不因按 Codec 过滤而掩盖物理身份歧义），或目标设备已被禁用/移除/不支持目标 Codec
- **THEN** 编码器初始化 MUST 失败，通过 OBS 错误接口向用户返回明确可操作的失败原因，并在日志中记录所请求的设备标识与当前可用设备摘要，绝不静默切换至其他 GPU

### Requirement: Verify actual encoder session and graphics device binding
系统 SHALL 在完成图形设备与编码会话绑定后双向核验二者归属同一目标物理适配器，并在日志中输出所选实现信息、API 版本、平台信息与设备绑定结果。

#### Scenario: Reject mismatched session and graphics device binding
- **WHEN** 创建的 D3D11 设备反查到的适配器 LUID 或 VPL SetHandle 状态、会话版本或平台属性与目标物理 Intel GPU 不一致
- **THEN** 编码器初始化 MUST 中止并清理已分配资源，返回明确错误而不继续编码
