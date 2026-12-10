# Spec Delta

## Purpose

提供基于物理硬件身份的 Intel QSV 编码 GPU 发现、展示、持久化保存与启动时确定性解析能力，使多 GPU 环境下用户可显式选择目标编码设备，同时避免虚拟显示副本干扰与静默换卡。

## ADDED Requirements

### Requirement: Discover physical Intel hardware adapters with codec capability
系统 SHALL 在模块加载及设备列表查询时枚举支持目标编码格式的物理 Intel 硬件 GPU，并排除软件渲染适配器及无对应硬件编码实现的虚拟显示副本适配器。

#### Scenario: Filter out virtual display duplicates and software adapters
- **WHEN** 主机同时存在物理 Intel 独显、物理 Intel 核显、IDD 虚拟显示产生的同名副本适配器以及 Microsoft Basic Render Driver
- **THEN** 可用设备列表 MUST 仅包含具有真实硬件编码实现的物理 Intel GPU，且不得重复列出虚拟显示副本或软件适配器

#### Scenario: Gate adapter visibility by target codec support
- **WHEN** 某物理 Intel GPU 硬件不支持当前编码器对应的目标 Codec（如核显不支持 AV1，但支持 HEVC）
- **THEN** 该设备 MUST 出现在其支持的编码器设备列表中，且 MUST NOT 出现在不支持的编码器设备列表中

### Requirement: Explicit device list and default non-render GPU preselection
系统 SHALL 在编码器属性中以可读方式列出所有符合条件的物理 Intel GPU（包含设备名称、独显/核显类型与 PCI 地址），不提供模糊的 `Auto` 隐藏选卡项；新建配置时 MUST 优先默认预选首个非 OBS 当前渲染 GPU 的可用 Intel 设备。

#### Scenario: Multi-Intel system with dGPU rendering OBS
- **WHEN** OBS 当前渲染在 Intel 独显上，且系统中存在支持 HEVC 的 Intel 核显
- **THEN** 新建编码器默认配置 SHALL 预选该 Intel 核显，同时在下拉列表中保留所有支持 HEVC 的物理 Intel GPU 供用户手动选择

#### Scenario: Single capable Intel GPU available
- **WHEN** 系统中仅存在一张支持目标 Codec 的物理 Intel GPU
- **THEN** 默认配置 SHALL 预选该唯一可用设备

### Requirement: Persist stable hardware identity without relying on runtime LUID
系统 SHALL 使用独立于单次系统启动的硬件身份组合（`VendorID:DeviceID:SubSysID` 与 `PCI Domain:Bus:Device.Function`）持久化用户的设备选择，并 MUST NOT 将运行时易变的适配器 LUID 或裸枚举序号作为持久化键。

#### Scenario: Persist selection across system reboots
- **WHEN** 用户在 OBS 设置中选定某张物理 Intel GPU 并重启操作系统导致适配器 LUID 改变
- **THEN** 再次启动编码时系统 SHALL 通过持久化的硬件身份正确解析到同一物理 GPU

### Requirement: Three-tier deterministic device resolution without silent model fallback
系统 SHALL 在编码器初始化时按三层规则解析持久化设备标识，且 MUST NOT 在所选 GPU 不可用时静默切换至其他型号的 GPU。

#### Scenario: Tier 1 exact hardware and PCI match
- **WHEN** 当前枚举到的物理 Intel GPU 中存在与已保存 `VendorID:DeviceID:SubSysID` 及 PCI BDF 完全一致且支持目标 Codec 的设备
- **THEN** 系统 SHALL 绑定该设备并核实底层图形设备与编码会话归属同一物理适配器

#### Scenario: Tier 2 unique physical model re-match after PCI address shift
- **WHEN** 已保存的精确 PCI BDF 未命中（例如更换 PCIe 插槽或 BIOS 重排总线），但当前系统中仅唯一存在 1 张匹配已保存硬件型号（`VendorID:DeviceID:SubSysID`，若子系统不可区分则为 `VendorID:DeviceID`）且支持目标 Codec 的物理 Intel GPU
- **THEN** 系统 SHALL 重新匹配该唯一同型号设备并继续初始化，同时在 OBS 日志中记录 `WARNING` 说明 PCI 地址已变更

#### Scenario: Tier 3 ambiguous or missing device fails explicitly
- **WHEN** 精确 PCI BDF 未命中且系统中存在多张同型号 GPU（无法消歧），或目标设备已被禁用/移除/不支持目标 Codec
- **THEN** 编码器初始化 MUST 失败，通过 OBS 错误接口向用户返回明确可操作的失败原因，并在日志中记录所请求的设备标识与当前可用设备摘要，绝不静默切换至其他 GPU
