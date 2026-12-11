# 08 · 同卡纹理输入与多适配器编码架构复评

> 研究基准：仓库 `e65358b3c091390997a6bcfda492c7d84ed278c0`。项目主线决策见 [AGENTS.md](../../AGENTS.md)、[P1.1 当前设计](../../openspec/changes/p1-1-architecture-assessment/design.md) 和 [长期研究 Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。本报告只作架构评估，不批准生产数据通路改造或新的整机测试。HAGS 保持开启，所有测试环境仍须隔离。

## 1. 结论摘要

项目需要同时回答两个相互独立的问题：用户选择哪块 Intel GPU 编码，以及 OBS 如何把帧交给该 GPU。现有 P1 证明了通过 oneVPL `DeviceLUID` 精确选择 B580 或 UHD 770，并在两者上编码 HEVC 的可行性；它只实现普通帧输入，不能证明 raw-only 是合理的产品数据通路。

同卡基线应采用 OBS 33 的 GPU 编码纹理入口。最有价值且复杂度适中的首个候选，是保留当前 oneVPL 初始化、参数协商、异步任务和码流交付，取得一个 VPL 内部分配的 NV12 编码表面，通过 `FrameInterface->GetNativeHandle` 取得其 D3D11 资源，在匹配的 OBS 纹理上执行 keyed-mutex 保护的 GPU 复制，再提交给现有异步编码流程。该方案有明确 API 和上游行为依据，能避开当前每帧的 CPU 可读回读、VPL WRITE Map 和 CPU 平面复制；它仍会做一次 GPU 复制，不能宣称零拷贝。尚未在本项目中验证原生资源复制与 VPL 运行时对 D3D11 immediate context 的同步契约，因此它是优先验证候选，不是已选定的生产架构。

先用该候选建立同卡 B580 插件纹理编码与官方 B580 QSV 的可比基线。若同卡插件仍有明显退化，先拆分 OBS 纹理集成、设备/表面处理、参数生效值和 VPL 编码后端差异。只有同卡基线可信后，才把 B580 渲染、UHD 770 编码的额外差异归到跨卡交付与不同硬件，并评估其端到端收益。现有 raw 路径保留为已验证的兼容及对照路径，E/F 结果说明其高负载代价可能很大，不构成优先修复 OBS raw 回读或放弃跨卡编码的理由。

**当前建议：** 暂时保留 oneVPL 后端与显式 LUID 绑定，先做同卡纹理原生句柄 GPU 复制的短隔离可行性探针。若原生句柄访问或同步需要额外复杂机制，再以 oneVPL surface import/自有纹理池和有限复用的官方 QSV 分配器作候选比较。暂不直接移植整个官方后端，不直接实现跨卡异步通路，也不将任何候选提升为产品契约。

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

1. **先完成可行性探针**：same-adapter VPL internal surface native handle + D3D11 copy。只改隔离 probe，不改 encoder 生产代码，不启动游戏/3DMark。
2. 探针若符合所有权、设备/格式与同步契约，制定小范围 OpenSpec Change，新增 OBS texture encoder entry/routing 与内部 surface GPU-copy feeder，复用现有 VPL encode task/packet code。覆盖同卡设备识别、纹理锁失败、资源失败、异步 BUSY/无输出、PTS/B-frame、停止/重启和 raw fallback。
3. 用 Portable OBS 建立官方 B580 QSV texture 与插件 B580 texture 的同卡功能/性能基线。若差异小且产物有效，再开展用户确认的真实负载验证。
4. 同卡路径可信后，单独决定跨卡传输方案。以现有 raw 路径作功能/性能对照，再通过有界 staging microbench 判断其潜在改善价值。只有当具体数据支持时再研究 D3D12/cross-adapter sharing。
5. 结果满足实际目标后，才扩大 codec/pixel format。未来的共用应围绕已经实测重复的设备绑定、surface ownership、OBS 路由和异步输出；格式转换、参数 negotiation、HDR/color metadata、bitstream 与 ROI 按 codec/format 形成专属契约。

目前不需要用户决定逐函数实现、配置项或测试命令。真正需要共同讨论的是同卡纹理探针结果之后是否批准新增生产输入路径，以及同卡对照达到何种可接受差距后进入跨卡方案。正式整机测试仍先共同确定条件。

## 8. 来源

- OBS 33.0.3 encoder capability/callback：[obs-encoder.h](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.h)、[OBS GPU encoder thread](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c)、[OBS texture queue](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c)。
- OBS 官方 QSV route 与 same-card copy：[obs-qsv11.c](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/obs-qsv11.c)、[QSV encode surfaces](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/QSV_Encoder_Internal.cpp)、[D3D11 texture copy/keyed mutex](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/common_directx11.cpp)。
- oneVPL 2.17 surface API and import contract：[mfxstructures.h](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h)、[mfxmemory.h](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxmemory.h)、[surface sharing example](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/doc/spec/source/snippets/prg_surface_sharing.cpp)
- Existing project evidence：[report 03](03-experiments-and-findings.md)、[Time Spy E/F report 07](07-timespy-replay-pilot.md)、P1.1 engineering/release record [report 06](06-p1.1-architecture-assessment.md)。
- Existing third-party oneVPL OBS texture prototype at pinned commit [`df720ee2b1cb2449d661bad8ffd60dc7347b64e2`](https://github.com/HEIHUAa/obs-qsv-onevpl-boost/tree/df720ee2b1cb2449d661bad8ffd60dc7347b64e2): it maintains an owned D3D11 texture pool, pre-imports pool resources with `ImportFrameSurface`, and copies OBS texture under keyed mutex before encode. This corroborates feasibility of the pattern only; it is not upstream OBS evidence or a validation of that project's correctness/performance. No direct dependency or code was added.

