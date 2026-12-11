# 08 · 同卡纹理输入与多适配器编码架构复评

> 研究基准：仓库 `e65358b3c091390997a6bcfda492c7d84ed278c0`。项目主线决策见 [AGENTS.md](../../../AGENTS.md)、[P1.1 当前设计](../../../openspec/changes/archive/2026-12-11-p1-1-architecture-assessment/design.md) 和 [长期研究 Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。第 1–9 节保留评估与探针阶段的判断。维护者随后批准第一版同卡实现；当前实现与验收范围以第 10 节为准。HAGS 保持开启，所有测试环境仍须隔离。

## 1. 结论摘要

项目需要同时回答两个相互独立的问题：用户选择哪块 Intel GPU 编码，以及 OBS 如何把帧交给该 GPU。现有 P1 证明了通过 oneVPL `DeviceLUID` 精确选择 B580 或 UHD 770，并在两者上编码 HEVC 的可行性；它只实现普通帧输入，不能证明 raw-only 是合理的产品数据通路。

同卡基线应采用 OBS 33 的 GPU 编码纹理入口。最有价值且复杂度适中的首个候选，是保留当前 oneVPL 初始化、参数协商、异步任务和码流交付，取得一个 VPL 内部分配的 NV12 编码表面，通过 `FrameInterface->GetNativeHandle` 取得其 D3D11 资源，在匹配的 OBS 纹理上执行 keyed-mutex 保护的 GPU 复制，再提交给现有异步编码流程。该方案有明确 API 和上游行为依据，能避开当前每帧的 CPU 可读回读、VPL WRITE Map 和 CPU 平面复制；它仍会做一次 GPU 复制，不能宣称零拷贝。隔离探针已验证此方式在本机两块 GPU 上编码变化帧并正确解码，且不需要应用显式的逐帧 Flush 或 GPU 完成等待。生产架构仍未选定，原因是活动编码时内部表面获取观察到偶发长等待，且 OBS keyed-mutex 集成尚未验证。

先用该候选建立同卡 B580 插件纹理编码与官方 B580 QSV 的可比基线。若同卡插件仍有明显退化，先拆分 OBS 纹理集成、设备/表面处理、参数生效值和 VPL 编码后端差异。只有同卡基线可信后，才把 B580 渲染、UHD 770 编码的额外差异归到跨卡交付与不同硬件，并评估其端到端收益。现有 raw 路径保留为已验证的兼容及对照路径，E/F 结果说明其高负载代价可能很大，不构成优先修复 OBS raw 回读或放弃跨卡编码的理由。

**当前建议：** 暂时保留 oneVPL 后端与显式 LUID 绑定。原生表面 GPU copy 探针已达到机制可行性目标，适合作为第一版同卡纹理后端的实现候选。生产实施仍需用现有 VPL task/backpressure 机制验证活动回调的 surface 获取延迟，并在 Portable OBS 校验 keyed-mutex 交接。若延迟尾部持续影响 OBS 纹理队列，再比较 oneVPL surface import/自有纹理池和有界复用的官方 QSV 风格 surface pool。暂不直接移植整个官方后端，不直接实现跨卡异步通路，也不将候选提升为正式产品契约。

## 2. 项目目标与架构分层

项目的独特价值是让用户在 Intel 独显与核显并存时，能够明确选择编码设备，并由游戏/OBS 渲染 GPU 与编码 GPU 分工。项目仍须达到硬件编码器应有的帧连续性、画质、音画同步、生命周期稳定性和易维护性。降低后台录制对游戏体验的影响是端到端质量目标，不意味着必须把所有损耗归因到某一个 GPU、OBS 或历史 HAGS 故障。

架构应将以下决策分开，但不要提前建泛用框架：

1. **编码器与设备选择**负责能力发现、持久化设备身份、LUID 匹配、VPL session 和明确失败。它不能静默改变用户选定的 GPU。
2. **OBS 输入路径**按渲染适配器和编码适配器的实际关系选择。同适配器且纹理格式可用时走纹理；异适配器时由跨卡传输实现负责。普通帧输入只作必要的兼容、回退或实验对照。
3. **HEVC/VPL 编码后端**负责有效参数协商、输入表面交接、异步提交与同步、码流和时间戳。输入搬运细节与通用输出任务管理可分开演进，但在第二种 codec/像素格式或确有重复前，不需要创建抽象 codec 框架。

现有 `VplRuntime` 的模块级 loader、LUID 解析和每实例 D3D11/VPL 生命周期解决了本项目最核心的设备选择问题，已有双卡实验支撑保留其方向。普通帧 `EncodeFrame` 是当前唯一数据入口，代码把取得 VPL surface、CPU Map、NV12 复制、异步提交和包处理串在一起；为纹理路径增加一个“填充同一编码 surface”的入口，可以复用已有编码状态机，而无需复用 raw 的搬运步骤。

## 3. 源码与接口事实

### OBS 33.0.3 的 GPU 编码入口

核对基准为 OBS `33.0.3` commit [`f2aa9ce69caa7239ef26660b5889de4f53d9880e`](https://github.com/obsproject/obs-studio/tree/f2aa9ce69caa7239ef26660b5889de4f53d9880e)。公开 `obs_encoder_info` 支持 `OBS_ENCODER_CAP_PASS_TEXTURE` 和 `encode_texture2`。D3D11 GPU 编码纹理以 NV12 两个 `gs_texture_t*` plane wrapper 表示，并提供同一 NV12 共享纹理的 32-bit shared handle。编码回调接收 PTS、`lock_key` 与 `next_key`，由 OBS GPU encoder 线程调用。

OBS 的纹理输出队列有固定小池。callback 返回后，OBS 按 `next_key` 交还纹理，纹理会再进入可用队列。编码器回调可以同步等待，但若把尚在异步编码器中读取的 OBS 纹理直接归还，就会与 OBS 重用该纹理冲突。官方 QSV 的 `simple_copytex` 先取得 keyed mutex、把纹理复制到编码器自己的表面、释放下一个 mutex key，再向编码器异步提交自有表面。这种一次 GPU 复制同时建立了纹理所有权边界和 OBS/VPL 队列边界。

OBS 官方 QSV 已展示适用于同卡/异卡路由的注册模式：公开 texture encoder 在 `create` 时读取 `obs_video_info.adapter`，当 texture 输入不适用时调用 `obs_encoder_create_rerouted` 转到内部普通帧 encoder。对本项目，等价判定应把 OBS 渲染 adapter 与选择的编码目标映射到 DXGI LUID，而不是比较 GPU 名称；同一可见 encoder 可以在 create 阶段进入 texture backend 或内部 raw fallback。`obs_encoder_create_rerouted` 会复用同一设置对象且要求编码类型和 codec 相同。D3D11 GPU encode callback 在 OBS GPU encode worker 上执行，回调本身不代表 OBS graphics context 当前已进入；插件自己的 D3D11 device/context 应承担 copy，遵守其 multithread protection 和 VPL 提交顺序。究竟通过 OBS adapter ordinal 获取并校验 DXGI LUID，需在实现探针中验证映射假设。

OBS 在只有纹理编码消费者时可轮换复用转换纹理；普通 raw consumer 同时活动时，`queue_frame` 会额外把转换纹理复制到编码纹理。这说明 texture-only 与 texture+raw 的成本不等价。现有 E/F 纯 raw 测量不能代替纹理路径基线。

官方 QSV 的 `obs_qsv_create_tex` 根据 OBS 渲染 adapter、NV12/P010 texture 活跃状态及缩放条件决定纹理或普通帧 fallback，并使用不同 encoder ID reroute。其 GPU-copy/keyed-mutex 路径是同卡输入的具体参考。官方 encoder 的设备与 D3D11 资源管理属于 OBS 原生 QSV 体系，不能据此推断它提供项目要求的任意目标 LUID 选择。仅将 `.encode_texture2` 添加到当前 encoder 并不完整：还要正确决定何时该 encoder 能接收所选编码设备可访问的纹理，并为不适用情形定义明示的路径。

### oneVPL 表面与编码契约

核对基准为 libvpl API 2.17 commit [`ec718e8ede859f16d29c3cdeba3a3025031bc83d`](https://github.com/intel/libvpl/tree/ec718e8ede859f16d29c3cdeba3a3025031bc83d)。项目当前采用 `MFX_IOPATTERN_IN_VIDEO_MEMORY`、`MFXMemory_GetSurfaceForEncode`、`MFXVideoENCODE_EncodeFrameAsync` 及引用计数式表面生命周期。`mfxFrameSurfaceInterface::GetNativeHandle` 和 `GetDeviceHandle` 是 API 2.0 表面接口的一部分，可用于检查视频内存资源及所属设备。两者都原样返回借用 handle，不增加底层 COM 引用；不得对其调用 `Release`，也不得在持有 VPL surface 引用之外使用该资源。该契约与本项目此前发现的 GetHandle 所有权错误具有相同风险形态。

VPL 文档建议通过 surface interface 管理 runtime-owned surface，释放本地表面引用后 runtime 仍可持有异步任务引用。`ImportFrameSurface` 则把应用资源包装为 VPL surface，API 头文件将 D3D11 类型/导入结构放在 `ONEVPL_EXPERIMENTAL` 区域，且文档要求在 import 前完成外部同步。若使用 import 选项，应在运行时确认导入实际采取共享还是复制，不能只因请求了 `IMPORT_SHARED` 就声称零拷贝。

VPL 的 native handle 足以让“取得内部编码面并 GPU copy”值得验证，但目前资料没有证明该 runtime 资源能在本项目调用时安全地由应用 D3D11 context 写入，或证明 VPL 与应用调用在所有驱动上的同步行为。现有创建逻辑开启了 `ID3D10Multithread::SetMultithreadProtected(TRUE)`，这是有帮助的保护条件，仍不能代替正确验证 surface 是否处于应用可写所有权阶段、设备身份/格式/子资源匹配、提交顺序和释放顺序。

### 上游实现与本地测量

- OBS 原生 QSV 的 Windows texture encoder 以 `encode_texture2` 消费 OBS 纹理，调用 `OpenSharedResource`、`IDXGIKeyedMutex::AcquireSync/ReleaseSync` 和 `CopySubresourceRegion`，再对自己的编码 surface 提交异步编码。这是同卡路径行为证据，并非要求逐字照搬其旧式 allocator 或锁策略。
- 本机实验报告 03 显示：B580 上同卡打开 OBS 风格 shared keyed-mutex texture 成功；UHD 770 上打开 B580 resource 得到 `E_INVALIDARG`。这排除了当前这种直接 `OpenSharedResource` 跨卡办法，不排除其他显式跨适配器机制。
- 合成编码实验报告 03 中，VPL 内部分配表面在 UHD 770 `LowPower=ON` 时约 211 fps，而 VPL system-memory 输入约 115.5 fps；B580 对应约 312 fps 与 207 fps。它说明所测硬件/参数下视频内存内部表面有价值，但并未比较 GPU texture copy、OBS 官方 QSV 纹理路径或真实工作负载。
- P1.1 E/F（报告 07）在没有编码器的空 raw consumer 下，观察到图形分较 capture-only 低约 4.16%、GT1/GT2 OBS 渲染时隙失约 46.3%/59.5%、`download_frame` P99 50.487 ms。该数值定位到这轮 raw staging/map/交付路径的长尾；不是整个插件损失的可减项，也没有量出 VPL 后端增量。
- Time Spy 单轮正式插件对照的同卡 B580 图形分比官方 B580 QSV 低 7.70%，UHD 770 配置低 5.10%。它们同时改变了 OBS 输入路径、后端和/或编码设备，不能由此单独判断 VPL 慢、跨卡慢或 raw 慢；也不能将 E/F 的 4.16% 与 7.70% 相减得出插件纯后端成本。

历史 Arc/HAGS 编码过载已在维护者当前的官方 B580 QSV 环境中解决，机制未知。该事实不改变项目目标，也不将该历史故障与 raw Map 长尾建立因果关系。优先解释未来新路径和官方路径的可观察差异；只有常规差异不足以解释异常时，再将驱动/Windows/HAGS 隐蔽交互作为深层调查线索。

## 4. 同卡纹理候选方案比较

| 候选 | 预期收益 | 代价与风险 | 当前判断 |
|---|---|---|---|
| 保持普通帧 + VPL internal surfaces | 现有代码、契约及回归成熟，继续支持明确选卡与 raw 输入 | 每帧涉及 OBS 普通帧回读、CPU 交付、VPL WRITE Map 和 CPU copy；E/F 证明 raw 入口可在高负载下严重退化 | 保留为兼容/对照基线，不作为同卡正常产品路径的默认依据 |
| VPL internal surface native handle + D3D11 GPU copy | 复用当前 LUID/session/async/task/packet 机制；避开 CPU raw readback 与 `Map(WRITE)`；只增加纹理交接与 GPU copy | 必须验证 native resource 格式、设备、surface 可写阶段、context 线程安全、GPU 排序和 OBS keyed mutex 协议；维度 padding 及错误恢复需完整处理 | **优先做短隔离可行性探针**。若运行时契约成立，这是当前看起来组件最少的方案 |
| 插件拥有 D3D11 texture pool，再用 VPL `ImportFrameSurface` 注册 | 拥有可预测的纹理池/复用周期；可以沿用 GPU copy 与异步编码面生命周期 | 依赖 experimental runtime API 和目标驱动支持；增加池、导入表面引用/回收、池容量与背压状态；每帧仍有 GPU copy | 第二候选。只有 native-handle 直接写路径受限、或 import pool 实验证明显著更易维护时再比较 |
| 把 OBS shared texture 直接 `ImportFrameSurface` 后异步编码 | 理论上可消除插件侧 GPU copy | VPL import 当前标记为 experimental；可能内部复制；OBS callback 返回后纹理会重用，而 VPL 异步读可能尚未结束，需要延长锁持有或同步等待，反而破坏低延迟异步和 OBS 小队列 | 不作为首个实施方案。需要先证明资源可被安全保留/交还及 runtime 确实共享 |
| 移植/复用整套 OBS 官方 QSV backend | 有成熟 texture callback、D3D11 surface copy、OBS codec/reroute 契约参考 | 官方后端包含旧 allocator、全局设备/session/锁和 codec 细节；任意目标 LUID 并非其目的；大规模复制会形成第二套难同步的后端 | 复用窄小契约和路由模式，避免整体 fork。若候选 VPL 路径失败，可用最小外部分配器 PoC 作对照 |

推荐分阶段使用同一 VPL backend：texture 路径仅负责取得编码面并填入 GPU 图像，raw 路径仅负责映射及 CPU copy，之后共享同一参数协商结果、`EncodeFrameAsync`、有序 sync point、码流缓冲和 packet 输出。不要在此阶段把两种输入抽象成普遍适用的大型 interface。首先保留各自清楚的入口函数，在真实重复机制出现后再收敛。

设备路由必须用 LUID 或可证明与 LUID 等价的设备信息，而不是设备商品名。若 OBS 渲染 LUID 与用户保存的目标编码 LUID 相同，选 texture create route；不相同则不能把当前纹理直接交给目标设备，使用内部 raw route 或未来明确支持的跨卡 route。OBS 官方 QSV 的 `obs_encoder_create_rerouted` 提供了同一用户 encoder 在 create 阶段选择 texture/raw implementation 的现成模式。需确认 adapter ordinal 与本机 DXGI enumeration 一致，并在日志中记录两侧 LUID 和最终 route。默认 adapter 和不可用设备错误仍遵守 P1 的不静默换卡契约。

## 5. 跨卡传输的后续边界

跨卡问题不能由同卡纹理支持自动解决。已有实验否定“把 B580 OBS shared handle 直接在 UHD 770 D3D11 device 上打开”的实现。现有普通帧路径是一条完整、已验证的兼容途径，但 E/F 说明它会遭遇 OBS graphics thread 的长尾等待，尤其不适合未验证地作为 1440p60 高负载的默认性能方案。

若同卡基线建立后跨卡依然是目标场景瓶颈，候选包括：

- 通过 OBS 普通帧 path 获得成熟 CPU 可读数据，作为功能参照和简单 fallback。它避免自建跨卡共享协议，但将同步 staging/map 等待留在 OBS 路径。
- 在 B580 texture callback 中把输入拷入 B580 所有的 staging ring，尽早释放 OBS keyed mutex，再用完成查询/事件在后续消费已完成 surface，交给 CPU 和 UHD VPL。它可能把等待从 OBS graphics thread 移走，但不会消除 B580 readback、系统内存带宽、到 UHD 输入面的写入、队列占用或 GPU 依赖。ring 满时要给出有界背压/丢帧/阻塞语义，并保持 PTS 单调及录制质量目标。
- D3D12 cross-adapter heap 或其他共享机制。工程与同步复杂度较高，当前 direct D3D11 失败不足以证明它有价值，也不足以排除它；应先由同卡基线和隔离传输微测给出明确收益假设。

普通帧路径可继续作为可选 compatibility fallback / 对照，但对跨适配器的路由、性能提示、失败行为和用户选择必须显式化。任何 fallback 都不能静默改用另一张编码 GPU。

## 6. 如何建立有解释力的性能基线

建立三层证据，避免用一次 Time Spy 总分倒推出某个 API 的成本。

### A. 短隔离机制验证

在硬件 VPL probe 中，为 B580 和 UHD 770 各自取得 VPL 内部 encode surface，调用 `GetNativeHandle` / `GetDeviceHandle`，核对资源类型、D3D11 纹理描述、格式、尺寸和 LUID。创建同适配器 NV12 shared keyed-mutex 源纹理，按 OBS 的 key 协议 acquire、copy 到 VPL surface、release，再提交异步 encode，验证编码输出、时间戳和清理。与当前 `Map(WRITE)` synthetic path 用同一帧数据做短 ABBA 顺序对照，记录每帧 `GetSurface`、native-copy enqueue/等待、`EncodeFrameAsync`、sync、码流处理的墙钟时间。

该测试能回答原生 surface 能否安全使用、VPL driver 是否接受 GPU copy 结果，以及是否避免 CPU Map/copy。它不能证明 OBS callback 集成、OBS 队列/backpressure 或游戏帧时间收益。若 copy 与 VPL context 交错出现数据错帧、死锁或未定义同步，需要立即停在机制研究，不用整机实验掩盖问题。

### B. Portable OBS 同卡后端基线

使用同一 OBS 33.0.3 Portable、同一 B580 渲染适配器、相同活动场景/捕获源、输出分辨率/FPS/NV12 色彩属性和录制/回放配置，比较官方 B580 QSV texture 与插件 B580 texture。确认实际加载 DLL、encoder ID、GPU encode callback 命中数、纹理 handle LUID、VPL/QSV 实际 adapter、有效参数和是否有任何 raw consumer。检查 OBS render lag、编码 callback duration、encoder backlog/编码跳帧、每轨音画时间戳和持续时长、HEVC 解码帧数、关键帧/参数集、文件大小及画质样本。

相同 UI ICQ 值不自动意味着等画质、等体积或等驱动参数；应记录 `Query/Init/GetVideoParam` 有效值，并先把输入/纹理集成比较与后续编码质量标定分开。Portable 静态/可控场景可用于稳定的功能和后端时序比较，不能代替正式游戏场景的游戏帧时间结果。

### C. 用户确认后的真实负载验证

同卡两种 encoder 路径与实际目标组合确定之后，再由用户确认最小现实负载对照，优先复用已有完整 Time Spy 配置/产物或用户熟悉且可重复的 3DMark 流程。核心组应能回答：捕获本身、官方 B580 texture、插件 B580 texture、插件 UHD 770 encode 的端到端差别。只选能区分当前决策的组，不机械执行 T0–T4。HAGS 保持开启；每轮记录 HWiNFO、OBS 日志/profiler、进程/模块/配置、质量/码流产物和有效 workload 时间窗。这个对照说明系统内组合效果，不能单独隔离后端或传输因果；机制因果由 A/B 诊断补足。

## 7. 建议推进顺序与决策边界

1. 同卡 VPL internal surface native handle + D3D11 copy 的隔离可行性已验证。只改 probe，未改 encoder 生产代码，也未运行游戏/3DMark。
2. 生产实施需用小范围 OpenSpec Change 新增 OBS texture encoder entry/routing 与 GPU-copy feeder，复用现有 VPL encode task/packet code，并验证内部 surface 获取长尾、同卡设备识别、OBS keyed-mutex 失败路径、资源失败、异步 BUSY/无输出、PTS/B-frame、停止/重启和 raw fallback。
3. 用 Portable OBS 建立官方 B580 QSV texture 与插件 B580 texture 的同卡功能/性能基线。若差异小且产物有效，再开展用户确认的真实负载验证。
4. 若 VPL internal surface 获取等待影响 callback，先比较 owned/imported texture pool 与 QSV 风格的固定 surface pool，避免直接引入额外 worker 和第二套任务队列。
5. 同卡路径可信后，单独决定跨卡传输方案。以现有 raw 路径作功能/性能对照，再通过有界 staging microbench 判断其潜在改善价值。只有当具体数据支持时再研究 D3D12/cross-adapter sharing。
6. 结果满足实际目标后，才扩大 codec/pixel format。未来的共用应围绕已经实测重复的设备绑定、surface ownership、OBS 路由和异步输出；格式转换、参数 negotiation、HDR/color metadata、bitstream 与 ROI 按 codec/format 形成专属契约。

目前不需要用户决定逐函数实现、配置项或测试命令。真正需要共同讨论的是同卡纹理探针结果之后是否批准新增生产输入路径，以及同卡对照达到何种可接受差距后进入跨卡方案。正式整机测试仍先共同确定条件。

## 8. 来源

- OBS 33.0.3 encoder capability/callback：[obs-encoder.h](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.h)、[OBS GPU encoder thread](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c)、[OBS texture queue](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c)。
- OBS 官方 QSV route 与 same-card copy：[obs-qsv11.c](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/obs-qsv11.c)、[QSV encode surfaces](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/QSV_Encoder_Internal.cpp)、[D3D11 texture copy/keyed mutex](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/common_directx11.cpp)。
- oneVPL 2.17 surface API and import contract：[mfxstructures.h](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h)、[mfxmemory.h](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxmemory.h)、[surface sharing example](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/doc/spec/source/snippets/prg_surface_sharing.cpp)
- Existing project evidence：[report 03](../foundations/03-experiments-and-findings.md)、[Time Spy E/F report 07](../raw/07-timespy-replay-pilot.md)、P1.1 engineering/release record [report 06](../raw/06-p1.1-architecture-assessment.md)。
- Existing third-party oneVPL OBS texture prototype at pinned commit [`df720ee2b1cb2449d661bad8ffd60dc7347b64e2`](https://github.com/HEIHUAa/obs-qsv-onevpl-boost/tree/df720ee2b1cb2449d661bad8ffd60dc7347b64e2): it maintains an owned D3D11 texture pool, pre-imports pool resources with `ImportFrameSurface`, and copies OBS texture under keyed mutex before encode. This corroborates feasibility of the pattern only; it is not upstream OBS evidence or a validation of that project's correctness/performance. No direct dependency or code was added.

## 9. Same-adapter native-surface probe result

### Conditions and method

The reproducible probe is [`native_surface_probe.cpp`](../../../experiments/vpl-probe/native_surface_probe.cpp), built in Release from the pinned [libvpl source](../../../experiments/vpl-probe/README.md). The tested libvpl commit is `ec718e8ede859f16d29c3cdeba3a3025031bc83d` (API 2.17). It ran on the existing Windows 11 build 26300 host with HAGS left enabled, Arc B580 driver `32.0.101.9261`, and UHD 770 driver `32.0.101.7095`. OBS source used for API comparison is pinned at `f2aa9ce69caa7239ef26660b5889de4f53d9880e`. Build log, per-adapter stdout, executable, and transient HEVC outputs remain under the ignored `_sandbox/native-surface-probe-build/` directory. The streamed HEVC outputs were deleted after decode verification and were not committed.

Each adapter used an exact VPL `DeviceLUID` filter and a D3D11 device created for the matching DXGI adapter. The probe initialized HEVC Main, NV12, 2560×1440 at 60 fps, ICQ 28, TU4, LowPower on, AsyncDepth 4, and a GOP with B frames. It created four distinct NV12 textures on the same D3D11 device and cycled them through 48 frames. For each frame it acquired an internal VPL encode surface, checked `GetNativeHandle` type, dimensions, format, selected LUID and `Data.Locked == 0`, copied into the borrowed resource while holding the VPL surface, then submitted it. Three modes were tested: no explicit `Flush` or host wait, `Flush` without waiting, and `Flush` followed by a D3D11 event query before encode. Each stream was decoded by VPL and checked for 48 frames in repeating four-pattern order.

### Verified facts and measurements

- On both devices the native resource was `MFX_RESOURCE_DX11_TEXTURE`, `DXGI_FORMAT_NV12` (`103`), 2560×1440, single-sample, on the selected device LUID, with `Data.Locked == 0` after `MFXMemory_GetSurfaceForEncode`. Its D3D11 device COM identity matched the exact device passed to the VPL session.
- All three modes encoded and decoded 48 frames on each device. The decoded first-cycle luma means were approximately `43.5, 88.4, 133.3, 178.5`, and the complete stream matched the repeating pattern order. The test exercised changing content and detected stale or reordered pattern delivery.
- In the no-flush mode, the probe issued no per-frame CPU `Map`/`Unmap`, D3D11 `Flush`, or event wait. On these two local runtime/driver combinations, `EncodeFrameAsync` followed by the normal output synchronization yielded the correct order. This is empirical validation for the tested configurations, not a universal oneVPL guarantee.
- The copy-only event-query sample ran before any encode operation was submitted. B580 averaged 0.117 ms for the CPU `CopyResource` plus `Flush` call and 0.282 ms from command start until the event was observed complete. UHD 770 averaged 0.053 ms and 2.213 ms respectively. These are one short observation per device. Event completion includes driver/GPU scheduling and work ordered ahead of the marker, so these are not intrinsic copy-bandwidth figures.
- During the no-flush 48-frame encode, B580 `GetSurfaceForEncode` accumulated 23.5 ms, with a 12.9 ms maximum and four calls over 1 ms. UHD 770 accumulated 5.4 ms, with a 2.9 ms maximum and two calls over 1 ms. With no encode tasks in flight, this API averaged 0.047 ms (maximum 0.368 ms) on B580 and 0.023 ms (maximum 0.182 ms) on UHD 770. The difference is consistent with internal surface-pool/backpressure interaction, but these short runs do not establish a stable latency distribution or the exact driver cause.
- An initial probe version allowed more work in flight than negotiated AsyncDepth and used `Sleep(1)` retries on `MFX_WRN_DEVICE_BUSY`. Those runs included scheduler-extended busy sleeps and were excluded from the conclusion. The final probe limits in-flight work to negotiated AsyncDepth and follows VPL busy handling by synchronizing an existing point or oldest task before retry. The final no-flush runs had no BUSY retry sleeps.

Aggregate 48-frame encode times are not used as a performance comparison. The probe is not an OBS callback test, the GPUs have different hardware/runtime behavior, and one run per condition is insufficient for a throughput claim. The event-wait-per-frame mode sees prior encode work on the device queue and is not isolated copy latency.

### Contract interpretation and decision

oneVPL 2.17 documents `GetNativeHandle` as returning the native handle as-is without incrementing its reference count. The resource remains library-owned and has no lifetime guarantee after the VPL surface is released. The probe holds the VPL surface across the copy and takes/releases a temporary COM reference to the borrowed texture. `GetNativeHandle` documents resource access and lifetime but does not spell out an external D3D11 write fence or ordering contract. oneVPL's `Map(MFX_MAP_WRITE)` contract concerns CPU access and requires an unlocked surface; it does not prescribe CPU mapping around an external D3D11 copy. The test verifies `Data.Locked == 0` before the copy. D3D11 event queries establish command completion; `Flush` submits buffered commands but does not wait for completion.

This makes a VPL internal surface plus one same-device GPU copy a credible minimal same-card implementation candidate. It avoids raw readback and CPU mapping and did not require an explicit per-frame host wait on the tested driver/runtime pairs. The active-encode `GetSurfaceForEncode` delay tail is the main unresolved implementation concern. A production callback must not create unexplained OBS texture-queue holds. Keep VPL's task/backpressure behavior bounded and measure callback latency in Portable OBS. If the surface-acquisition tail persists with the production task queue, compare an imported private texture pool or QSV-style owned surface pool before adding a worker thread or a more complex transport layer.

The probe did not exercise OBS shared-texture keyed-mutex acquisition/release, OBS callback routing, color metadata, scaling, or cross-adapter input. Those are integration questions, not failures of the tested native-surface copy mechanism. No production source or formal P1 spec changed in this experiment.

Additional pinned interface references: [oneVPL 2.17 `mfxFrameSurfaceInterface`](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h), [oneVPL error handling guidance](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/doc/spec/source/programming_guide/VPL_prg_err.rst), [D3D11 `Flush`](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-flush), and [D3D11 event queries](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_query).


## 10. 同卡 OBS 集成与隔离回归

研究阶段最后一个源码版本为 `e2311b6`。实现版本为 `d1e7cb053b84dfd51ef8b92eea1d99d7254c4ee8`。使用单独的纹理 ID 便于手工指定输入路径，保存的原 raw encoder ID 仍可直接用于对照。纹理入口选择与 OBS render LUID 相同且支持 HEVC 的设备；显式保存异卡时启动失败。创建时检查 NV12 texture mix 和缩放方式，避免 libobs 在纹理不可用时转入普通帧回调。

每次回调先获取 VPL 内部表面，检查源 NV12 尺寸、目标未锁定及单层 D3D11 纹理，再按 OBS 传入的 key 获取 mutex，提交一次 GPU copy，释放到 OBS 指定的下一 key，复用原异步任务、B 帧时间戳及 packet 流程。OBS 在回调失败后也会沿用返回的 key，故释放成功前保持原 key。获取 mutex 使用剩余无进展预算，只接受 S_OK。没有引入第二套帧队列。参考[上游 GPU encode loop](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c)。

**回归条件与复现。** Windows、驱动、VPL 与 §9 同机；OBS 33.0.3 Portable 日志确认 B580 渲染、HAGS 开启、同一 B580 VPL 设备、实际 texture 入口。使用 windows-release clean build；构建件与实际 Portable DLL 的 SHA256 均为 `B02D7CA0E16D632D953916D6719ADCAA029370E1373F1688B5DA372CB67BEACF`。早期增量构建出现堆损坏；Ninja 头文件依赖表为空，插件与核心库可能使用不同的类布局。当机本地化 MSVC /showIncludes 前缀被 CMake 错误解码。修正后插件对象记录 60 项依赖，仅使用完整重建件作验收。

- Release CTest 两项通过。真实 libobs host 从 Portable 的 bin/64bit 运行，断言 B580 渲染时显式 UHD 配置启动失败且错误指出 LUID；原 raw 集成回归通过。`qsv_ma_hw_tests --texture-rejection` 分别传入空 handle 与真实 BGRA keyed-mutex 纹理，两者均得到期望的 fatal 错误，独立检查拒绝后原 key 仍可获取。
- 将 Release package 部署至项目内 Portable 后运行 `python tests/integration/run_portable_obs_suite.py --mode e2e --encoder-id obs_qsv_ma_hevc_texture --out-dir _sandbox/test-out/texture-marker`。输入为循环 1440p60 testsrc2 加每八帧变化的颜色标记，SDR 709 limited，ICQ 28，TU4，LowPower ON，AsyncDepth 4，GopRefDist 3。解码和媒体验证在 OBS 退出后执行。
- Hybrid MP4、独立回放、共享录制、停止录制后保存的回放、持续录制分别有 264、244、115、626、893 个视频包。五份均通过 HEVC 与四轨 AAC 解码、时间戳和轨时长检查；每六帧抽取的 Y/U/V 均随时间变化。逐帧解码的颜色阶段依次循环，五份分别覆盖 34、32、15、80、113 段。该标记能发现错色、倒序和跳过整个阶段；同一八帧阶段内部的细微重复仍可能通过。
- 持续 15 秒窗口中 OBS 输出总帧 901、编码跳帧 0、渲染跳帧增量 0、60.00 fps。三段 OBS gpu_encode_frame 中位数 1.292–1.309 ms，P99 2.276–2.412 ms，最大 10.644 ms。这些是回调墙钟用时，GPU copy 完成延迟须通过独立 GPU 计时判断。
- 两个编码实例的首个 300 帧窗口分别有四次 GetSurfaceForEncode 超过 1 ms，最大 4.059 和 4.959 ms。后续窗口回到微秒级；获取 surface 期间的显式 oldest-task 同步记录为零。分布与启动期分配及后续复用一致，驱动内部分配原因未经追踪；此计时只覆盖 surface 获取阶段。当前数据支持沿用已有队列。
- 原始输出在 `_sandbox/test-out/texture-marker/e2e_texture/`，验证摘要在 `_sandbox/texture-marker.log`，OBS 日志在 `_sandbox/obs-portable/config/obs-studio/logs/2026-12-11 20-11-11.txt`。UHD 770 的本地纹理证据仍限于 §9。实际游戏帧时间、相对官方 QSV 的性能和画质、跨卡传输均需另行验证。建议下一次共同确认的比较固定同一 B580、场景、录制配置与输出格式，先核对两组协商参数，再比较帧时间、输出连续性、体积与画质。
## 11. PR #4 复审后的性能对照候选版

源码 `75df7f7b41395ec7360293076911a9b04e934bb4`。§10 保留首版实测。当前 Release 的 surface 获取诊断已移除；需要追溯分项耗时时可在 §10 的提交复现，正常对照使用 libobs 自带的 gpu_encode_frame profiler。两种输入继续共用一套提交、同步和 packet 队列。

- OBS 将回调返回的 key 交给下一个 encoder 并写回纹理队列。渲染端复用时会以该 key 无限等待，调用处忽略 acquire 的返回值。插件先保留 lock_key，仅在 ReleaseSync 成功后更新；随后提交失败也保留已交付的 key。锁内仅有无异常的 D3D copy 命令，无分配、提前退出或析构重试。AcquireSync 仅接受 S_OK。为限制 GPU 编码线程在异常输入上的停顿，mutex 等待取剩余 VPL 预算与 1000 ms 的较小值。1 秒是故障退出策略，未测定为最佳延迟。timeout 表示未取得锁；abandoned 要求重建共享资源。释放失败或设备丢失时，插件可以报错并停止自己的编码实例，但无法保证某个 key 可用或修复 OBS 拥有的纹理队列。真实 abandoned、设备移除及释放失败未经注入。[OBS encode loop](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c#L145-L205) · [OBS 图形线程](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c#L464-L504)
- CopySharedTexture 核对源/目标单层、单 mip、单采样 NV12、目标设备归属、未锁定和裁剪原点。按 VPL 帧尺寸为右侧/底部填入相邻 NV12 区带，源/目标坐标保持色度对齐；对齐输入只复制一次。编码帧外的驱动物理分配空间不属于填充区域。raw 输入先验证完整 pitch、表面尺寸可容纳对齐写入。[oneVPL 编码指南](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/doc/spec/source/programming_guide/VPL_prg_encoding.rst#L46-L49)
- windows-release clean build，CTest 2/2；Ninja 插件对象的 60 项依赖包含 vpl-encoder.hpp。保留仅匹配已知乱码前缀的 CMake 修正。测试断言仍检查原有错误原因。真实硬件 --texture-rejection 除空 handle、BGRA 外，增加 NV12 错 key 等待，确认 timeout、fatal、无 packet、未推进返回 key，且原可用 key 可重新取得。
- 部署至项目 Portable，构建件与部署件 SHA256 均为 `9AF41D81BD5A7B8FD0C1489643A701E548F51853CCEA4754433612EA15D8524F`。两次各约 3.5 秒的独立 Hybrid MP4 录制使用 §10 动态标记源、1440p 画布、60 fps，分别设置输出 2560×1440 与 1920×1080。日志确认 B580 texture、ICQ、TU4、VDENC、AsyncDepth 4、GOP 120、GopRefDist 3。两份输出分别有 204、206 个 HEVC 包，四轨 AAC，均通过 verify_mp4（指定真实输出尺寸）及 verify_texture_video_changes，分别抽得 34、35 组变化 Y/U/V，两份均按序覆盖 26 个颜色阶段。1080p 验证可见尺寸和内容，未直接读取裁剪窗外字节。测试材料位于 `_sandbox/test-out/texture-review/`，首次 1440p 结束后立即请求关闭 OBS，测试等待退出超时（-999），文件日志已完成收尾；等待文件稳定后两次正常退出，第一次超时原因未定位。正常退出的进程级日志均报一个未释放分配，纯净 Portable 历史日志也出现同一计数，来源未定位。
- §10 的回放和共享实例覆盖仍对应原 DLL。本次以变更触及的输入交付和尺寸为回归范围；UHD 同卡仍为探针证据。下一步由维护者确认实际高负载场景与采集窗口，再比较同一 B580 的官方 QSV 与插件 texture。

## 12. B580 同卡完整 Time Spy 同期配对

2026-12-11，官方先、插件后，各一轮。采用报告 07 的普通完整 Time Spy、管理员 Portable OBS 33.0.3、托盘隐藏、TimeSpy 全屏游戏捕获和 HAGS。仅启用回放，配置为 1440p60 NV12 SDR 709 limited、HEVC Main、ICQ28、TU4、2 秒 GOP、2 B 帧、四轨 AAC、缓存 18000 秒/9999 MB。Advanced 配置选 Hybrid MP4，保存走回放 FFmpeg muxer。按进程 PID 核对加载路径，obs64.exe、obs.dll、obs-qsv11.dll 在两组哈希相同，插件组实际 DLL 与 §11 冻结件相同。录制、直播、虚拟摄像头均关闭，回放前仅 render 计数增长，未加载 raw 探针，两份退出 profiler 均无 download_frame。官方日志为 Texture、normal latency、11 surfaces、4 tasks；插件日志为 B580 NV12 texture、LowPower ON、AsyncDepth 4、LookAheadDepth 0、GopPicSize 120、RefDist 3。官方驱动内部参数仅以能观测到的字段为限。

|结果（官方 / 插件）|GT1|GT2|
|---|---:|---:|
|3DMark 平均 FPS|96.70 / 95.95|84.55 / 84.49|
|约 40 ms 一点的 FPS 样本 P10、P50、P90，官方|86.54、95.00、108.91|63.41、90.05、102.94|
|同上，插件|86.12、94.06、108.37|63.11、90.45、102.94|
|渲染错过 / 时隙，官方；插件|0/3423；0/3424|0/4326；0/4327|
|输出跳过 / 时隙，官方；插件|0/3424；0/3424|0/4326；0/4327|
|B580 板功耗中位 W|192.57 / 192.68|190.99 / 190.92|
|B580 D3D 使用率中位 %|97.7 / 97.6|97.7 / 97.2|
|OBS CPU 中位 %|1.01 / 1.09|1.17 / 1.25|
|CPU 封装功耗中位 W|45.56 / 44.30|45.21 / 40.14|

Result.xml 图形分 **14789 / 14729（插件 −0.41%）**，总分 14795 / 14813，CPU 分 14830 / 15314。以 workload UTC startTime 加 STARTED/COMPLETED 事件划窗；OBS 为内窗逐秒样本的首末差。硬件列按本轮 HWiNFO 表头定位，两个 GT 官方 30/37 点、插件 29/37 点。两组两段 B580 频率中位均为 2900 MHz，复制引擎与 UHD 媒体使用率中位均为 0%。插件 GT2 在开始后 6.75 秒才确认 D3D12 shared texture capture，官方在开始前已确认。双方 GT1 均在开始前确认，两组两段在成功 hook 后持续至图形窗结束。GT2 取相同场景进度 [7,73) 秒，两组采样 FPS 中位均为 90.91。CPU 段两组也有延迟 hook。全程渲染/输出跳帧计数官方 3/3、插件 1/1，官方的增量均落入 CPU 段，插件的增量在三个有效 workload 内窗之外。逐秒采样无法精确定位边缘单帧。

全进程 gpu_encode_frame 的中位/P99/max 为官方 0.933/4.227/108.276 ms、插件 0.935/5.570/23.591 ms。图形线程执行时间 P99 为 2.322 / 2.495 ms。上述聚合包括启停和非图形阶段，不能从中得到游戏单帧 P99。回放在本地时间 20:51:52 / 20:57:27 保存，两进程正常退出。官方 / 插件文件分别为 123448754 / 115588224 字节、331.467 / 298.417 秒、19888 / 17905 个视频包；HEVC 与四轨 AAC 全部解码成功，各轨 DTS 单调、PTS 唯一。以启动日志近似回放起点，在 GT1 +30 s 和 GT2 +40 s 分别取 180 帧，缩至 160×90 比较相邻 Y 平面，179 对中完全相同的官方为 0/22，插件为 0/8。样段未显示旧 raw 录制的大面积停滞。测试内容、捕获覆盖和空闲时长有差异，这些计数及文件大小不足以判定等画质或压缩效率。

预检时，停止缓存的 WebSocket 状态刚变为 inactive 即重启，一次请求后 30 秒内未恢复 active；在观察到 OBS 停止日志后再发起重启，保存、停止、再次开始和停止均成功，正常退出。此观察未定位前端或后端根因。单轮配对支持将冻结件作为后续跨卡研究的同卡对照，当前决策无需追加重复测试。若需判断亚百分比差距或同质量体积，须另行做反序重复或同源画质对照。

本地原件保存在 `_sandbox/texture-timespy-pair/`，包括 official-run、plugin-run 下的成绩包、回放、stats.jsonl、ready.json、done.json，两个 Portable 的退出日志及 profiler、连续 hwinfo.csv、analyze.py 和 summary.txt。两份成绩包 SHA256 分别为 `09be94eb9d3a4f5c1e84e21cb99d5a6b1778c37ae9fed02c52e74a8a9c63e46e`、`177ddfaabe432824ac1dc7856f89e7072d0eb9f5b34269cb98c033d18f7b64a6`。
