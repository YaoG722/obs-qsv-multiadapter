# 10. 从跨卡实验到首个工程版本

2026-12-12。复审对象是 main `c784435` 的公共 HEVC 后端与同卡入口、`82b4d12` 的跨卡负载实验及 `8206697` 的同源质量对照。研究分支通过导出源码并应用实验补丁构建 DLL。直接从该分支的顶层 CMake 构建得到的仍是同卡生产实现。

| 路径 | 当前可依赖的证据 | 工程判断 |
|---|---|---|
| Raw → 所选 Intel GPU | P1 设备选择、普通帧协商、回放及异步编码验证。高负载下仅注册空 raw consumer 就能造成大量 render misses。 | 兼容既有 ID、配置和输入契约；跨卡 texture 用户应走独立纹理回调。见[报告 05](../raw/05-p1-verification-report.md)、[报告 07](../raw/07-timespy-replay-pilot.md)。 |
| B580 texture → B580 native surface | 冻结 `75df7f7`，官方/插件图形分 14789/14729（−0.41%），两个图形窗口均无 render/output skip，插件 GT2 捕获晚 6.75 s。 | 维护者已接受同卡基线。保留原 DLL 对照，生产整合时回归 key 交接和动态视频。见[报告 08](../same-adapter/08-same-adapter-texture-architecture.md)。 |
| B580 texture → B580 staging → UHD native surface | 官方 B580/实验 UHD 图形分 14587/13989（−4.10%），两图形窗口均无 render/output skip；全输出分别跳过 1/27683、2/21740 帧。两份回放完整解码。 | 已有实际使用价值，优先工程化。一次固定顺序配对同时改变目标硬件、传输及编码工作点，不能拆出传输成本或推出长期稳定性。详见[报告 09](09-cross-adapter-delivery.md#full-time-spy-paired-screen-2026-12-12)。 |

本轮核对了两份冻结 DLL、负载成绩包与回放、同源输入、对照程序及四份 HEVC 的 SHA-256。冻结同卡 DLL 为 `9AF41D81BD5A7B8FD0C1489643A701E548F51853CCEA4754433612EA15D8524F`，冻结跨卡 DLL 为 `E854548A25A50BFC7208AF0A51A48C0E4BE4BDCE7D25FAB97473329BAE01D7FC`。同卡的另一批成绩不能和跨卡这批直接相减估计桥接开销。

## 保留同一个编码后端

- 固定过滤器的模块级 loader 在锁内枚举并按实现索引创建会话。配置以持久化物理身份解析，DXGI/VPL 通过扩展设备 LUID 对接。实例拥有目标 D3D11 device、immediate context 和 session，绑定后核查实际 D3D 设备及 VPL 平台信息。`QueryPlatform.DeviceId` 可用时补查型号，型号不能代替 LUID。选择源端 reader 时还需单独识别 OBS 渲染设备。[设备枚举与解析](../../../src/vpl-runtime.cpp) · [会话初始化](../../../src/vpl-encoder.cpp)
- 内部 surface 由 guard 管理 Map/Unmap/Release。已有异步逻辑区分 BUSY 屏障与受理任务，按 FIFO 同步；MORE_DATA 可表示已接收输入、当次无包。压缩包复制到有界待交付队列，VPL bitstream slot 可独立复用，OBS 回调每次至多暴露一个有效包。PTS 随输入帧，经重排读回 PTS/DTS。交付的对象生命周期和错误路径比省掉这次压缩数据复制更值得保留。[后端](../../../src/vpl-encoder.cpp) · [OBS 回调](../../../src/obs-hevc-encoder.cpp)
- standalone EOS 可 Drain 并返回尾包。OBS destroy 已经没有交包通道，正常关闭中的有界回收不能补交尾包，fatal 跳过 flush；编码器和 session 关闭后再释放目标 D3D 资源。新增源端 slot 与 reader 属于单个 encoder 实例，最后一个共享输出停止才销毁，不能跨实例带入旧 PTS 或指针。[现行交付与停止契约](../../../openspec/specs/vpl-hevc-encoding/spec.md)

## 同卡路径与跨卡入口的边界

同卡每帧打开共享源、查询 keyed mutex，借用当前 VPL surface 的原生资源，核对目标 owner、布局、crop 和锁状态，再 Acquire。回调预先保留 lock_key，只有 AcquireSync 返回 S_OK 才能复制，ReleaseSync 成功才公布 next_key。锁内只有 D3D copy 命令。之后编码失败也必须保留已经交接的 key。1080p 实验核过裁剪内的图像与顺序；对齐填充使用边缘复制，裁剪外像素未直接读回。错误 key 超时、无效输入已有隔离证据；abandoned、ReleaseSync 失败及设备移除仍以接口契约和失败清理为依据。插件不能单方重建 OBS 纹理池。[同卡复审与验收](../same-adapter/08-same-adapter-texture-architecture.md) · [OBS key 传播](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video-gpu-encode.c#L145-L205)

跨卡负载样本中 21741 次回调反复使用 11 个源 handle，open/validate 的直方图区间上界 P50/P99 为 0.5/3.1 ms，最大 15.434 ms；acquire、key return 和 Map 也各有长尾。各项最大值可能来自不同帧，这些数是主机墙钟时间。官方 QSV 同样逐帧 open。缓存源纹理值得单独 A/B，但数值 handle 的复用不能证明 resource identity；长持 COM 引用会改变池的销毁边界。需要证明同实例、换池、设备重建及并发 encoder 的失效协议，再考虑有界缓存。实时 key 和借自 VPL 的目标 surface 每次都必须重新处理。[官方同卡路径](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/common_directx11.cpp#L432-L464) · [实验分布与计数](09-cross-adapter-delivery.md#full-time-spy-paired-screen-2026-12-12)

实验替换了 texture ID 和同卡判定，还改写了 `EncodeFrameInternal` 的 raw 分支。直接把补丁移入 src 会破坏同卡入口与普通帧的独立 Y/UV stride、Map WRITE 和边缘填充。应以既有 texture ID 和解析后的源/目标 LUID 选择交付，raw、同卡、跨卡只在填充当前 surface 之处有必要分开。现行 texture 在未保存时偏好渲染卡，通用 adapter-selection 文字则写成优先另一张卡；共用的 `AdapterModified` 在缺少具体默认值时也会走通用预选。提案需同时覆盖属性、创建以及已保存键，特别测试视频尚未初始化再打开属性的情况。[实验入口补丁](../../../experiments/cross-adapter/portable.patch) · [实验目标上传补丁](../../../experiments/cross-adapter/native-update.patch) · [属性和创建](../../../src/obs-hevc-encoder.cpp)

## 单槽交付的收益、成本及失败边界

1. 第一帧只复制到 reader 的持久 staging slot，返回 key 和成功、无包。之后先 Map、上传并提交 N−1，再复制 N、归还 N 的 key，slot 的 PTS 随复制成功而更新。复制与读取之间有一次回调间隔，实测比同步单槽有更低的典型回调占用；代价是最后一帧尚未提交，而且上一帧的等待会推迟当前 OBS 纹理返还，即使此刻还没 Acquire 当前 key。一个槽先写 N 会覆盖 N−1。[三种调度的对照](09-cross-adapter-delivery.md#synchronous-and-delayed-staging-schedules)
2. 若 N−1 已产包而当前源 copy/key 失败，OBS 的失败回调会停止关联输出，本次包不能作为成功结果交付。不能重交 N−1，也不能以“成功、无包”掩盖丢输入。实验曾在丢输入后的输出看到解码错误；是否丢了编码器引用链中的哪一环未定位。正常停止的受理未交付尾部与运行中主动丢帧要分开计数。[OBS 分发](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c) · [背压及故障实验](09-cross-adapter-delivery.md#queue-backpressure-and-replay-lifecycle-controls)
3. 实验让源 Map 跨越整个 `EncodeFrame`，包括目标上传后可能发生的 BUSY/FIFO 同步。抛异常还会越过显式 Unmap。正式实现可以用作用域保护，只在复制目标数据期间持有映射；UpdateSubresource 返回后源指针即可复用，GPU 完成是另一时刻。不要为这项改善改变输入的提交次序。固定模式可移除三槽 FIFO、轮询、故障注入、逐帧读取 marker、计时文件及按全局第几个实例决定能否启动的开关。实验共用的 consume 把 WAS_STILL_DRAWING 当作成功但未消费；固定单槽必须显式保持满槽不能覆写。该状态是 DO_NOT_WAIT 的契约，此风险来自代码结构，未在阻塞 Map 上实测到。[源端实现](../../../experiments/cross-adapter/staging-trial.hpp) · [实例序号实验](../../../experiments/cross-adapter/order-control.patch)
4. READ Map(flags=0) 可等待 GPU，VPL 的 progress budget 管不到该 D3D 调用。现有样本支持先验证已测单槽时序，不支持承诺停顿上限。若持续等待有实证，可在提交前检查 readiness 并比较有界策略；过短超时会把一次迟到升级成共享输出同时停止。交换“交接 N”与“提交 N−1”的时序也需另测 source ownership、失败语义及延迟。第一版无需线程或常驻备用路径。
5. 原生整面上传依赖源/目标存储几何一致，UV 起点取源映射的 RowPitch × **存储高度**，上传时应验证目标 subresource、数组/mip、owner、crop/lock、平面连续性和设备状态。1440p 原件支持一个具体布局。1920×1080 有高度 padding，1918×1078 同时有行尾及底边 padding；对这些尺寸不能直接用可见区域的指针填满更大目标。可评估在选定目标 surface 上复用 Map WRITE 的逐平面填充，或在未覆盖的布局明确拒绝。解码样片应包含横纵方向变化的 Y/U/V 和边缘，测出实际 pitch 与 crop，再决定扩大支持范围。

## 历史问题在当前版本中的分量

| 观察 | 判断与最低成本的复核 |
|---|---|
| 后端 50 轮后停止即刻与静置时相差约 60 MiB，等时静置 c25/c50 都为 40 MiB，handles 均为 197。P1 Portable 52 轮对照未见超过官方 x264 对照的持续 handle 增长。 | 现有材料支持延迟回收/平台期。新跨卡版本针对源 reader、slot 和 COM 引用按相同静置时间观察最后输出 stop/restart，区别停止共享输出之一。出现持续斜率才扩展 soak。[报告 06](../raw/06-p1.1-architecture-assessment.md) |
| 个别退出等待超时，冻结插件和纯净宿主均见未释放分配。本轮事件测试正常退出，日志报零。 | 保留退出时机、确认窗口、最后输出及析构日志。复现时先同宿主对照；进程级计数无法定位到插件。 |
| WebSocket 零等待 stop/start 在官方与冻结同卡也失败。两次真实前端事件驱动的短回放成功，首次 target upload 453.311 ms，同实例 OBS 跳过 34/402 帧。 | 日常流程的 STOPPED 与 STARTED 都要实际观察。优先比较冷启动与同进程重启的 create→first packet、首 GOP、后续恢复和输出。曾经的准备实验把等待移到创建阶段，单测上传耗时不足以决定默认预热。[启动交叉实验及新事件记录](09-cross-adapter-delivery.md) |
| 三个实例各剩一帧 staging、六帧已受理未交付；两份保存片段都可解码。 | 单槽尾部是设计代价，六帧是该编码配置的观察值。核对最后一个输出停止、共享输出仍活动及启动新实例时的边界。长回放、真实脚本的文件移动及高占用下 save/restart 仍缺实用验证。 |

首个工程版本的验收重点是显式选卡、真实动态内容、可解释的开停、冷启动影响和正常回放。冻结同卡和跨卡二进制足以作为优化前的参照。同目标、同源的比较才适合评价另一种传输；D3D12 shared buffer/texture、双向 fence、两端跨 API 同步及 VPL import 的所有权与实际 shared/copy 标志各需自己的证据。可独立做小探针，待形成可解码的端到端路径再与 Staging 比较。[候选路线及 API 证据](09-cross-adapter-delivery.md#candidate-disposition) · [质量与码率比较方法](../../guides/rate-control.md)
