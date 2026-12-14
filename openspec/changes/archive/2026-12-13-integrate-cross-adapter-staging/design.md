# 设计 · 跨卡 Staging

## Context

生产版本与实验补丁的差异、冻结产物和上游依据见[复审报告](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/cross-adapter/10-staging-baseline-review.md)。本设计针对单个 texture encoder 的源端交付。录制与回放共享该 encoder 时只有一个帧序列。OBS 的返回通道每次最多携带一个包，失败时会停止该 encoder 关联的输出。

## Goals / Non-Goals

保留同卡能力与已存 texture ID，用户选择 GPU，按源、目标和实际资源布局决定交付。首版针对 Windows/D3D11/VPL HEVC SDR 环境；ICQ 跨设备补偿、常驻预热、源 handle 缓存、其他 codec 与 D3D12/Import 在本次设计以外。统一入口已由维护者于 2026-12-12 确认。[入口取舍与配置证据](../../../../docs/adr/0004-hevc-entry.md)

## Decisions

1. **入口与身份。** 保留已验收的 texture ID 与持久化键，停止注册普通帧 ID。通过实际 encoder mix 核对 NV12 texture；缩放开启时要求 GPU 缩放。无活动纹理时说明可调整的设置。按实例解析 render LUID 后选择同卡 copy 或跨卡 reader。只有跨卡实例分配源端独立 device/context 和 staging texture。已有设备键优先解析。无用户值时在属性和创建中都预选支持 HEVC 的渲染卡；无法识别时保留未选择，等待用户显式选择。启动跨卡还须能识别源卡。用日志记录入口、源/目标和有效编码参数，避免将实际落到 raw 的运行计为 texture 成功。
2. **固定时序。** 首帧在 OBS 提供的 key 下把源复制到一个自有 slot，成功返还 next_key 后记录有效 PTS。下次回调先消费 slot，再接受新帧。复用句柄以及同一纹理重复显示时均使用当次 key 和原始 PTS。只持有当次源 COM 引用，不在 key 临界区等待目标 VPL。单槽使最坏的未提交尾部为一帧。三槽及 worker 会新增积压或取消边界，当前没有覆盖这些成本的证据。
3. **缩短 Map 生存期。** 保持 VPL surface 的申请、填充失败清理、提交、同步和 packet 复制在同一后端。可以先取得目标 surface，再进入只负责填充的短作用域：对源 Map READ、验证布局、调用目标 context 的 UpdateSubresource、退出作用域 Unmap；完成后再提交及处理 BUSY/FIFO。用 RAII 覆盖错误和异常。成功返回的上传调用已取得 CPU 数据快照；GPU 排序依赖同一目标设备/context 的既有交付关系。后端保留独立 planes/stride 与 Map WRITE，继续供探针、硬件矩阵及受支持的 padding 填充使用；同卡保留直接 GPU copy。无需为整个后端引入一套通用传输接口。
4. **布局边界。** 按资源描述和帧布局选择填充方式；1440p 是有真实负载证据的验收点。不得把 B580/UHD 型号或 2560×1440 写成布局白名单。原生整面上传要求源 NV12 平面有可验证的公共 pitch、源存储高度与 UV 起点、目标默认资源的像素范围匹配，单 mip/array/sample、合法 crop、未锁且属于目标设备。计算时检查范围与溢出。验证失败须在读取越界或提交前退出。直传只读有依据的区域，UV 起点取源存储高度 × RowPitch。存储几何不同时，若源两平面范围明确且目标支持写映射，可复用逐平面复制与边缘填充，并核对实际 crop、右边和底边。其余布局给出错误。它只替换目标表面填充，源仍由 texture reader 交付。OBS 33.0.3 主视频 reset 会将宽向下对齐至 4、高至 2。用独立 surface 探针覆盖精确 1918×1078；Portable 分别记录 mix、资源描述、可见 crop 与解码尺寸。GPU rescale 可产生单独 mix，也要读回实际值。[OBS 主输出对齐](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs.c#L1539-L1547)
5. **失败与停止。** 阻塞 Map(flags=0) 延续已测单槽路径；它没有应用层时限。若出现持续停顿，再比较提交前 readiness 检查和有界等待。普通迟到保留待消费帧，禁止跳过输入或把短暂等待直接升级为 fatal。同步/设备调用确实失败时记录 HRESULT 或 VPL 状态。先保存调用者给出的 next_key，再初始化返回 key 为 lock_key，Acquire 仅接受 S_OK。Release 成功才更新返回 key；随后的提交失败不能撤销已发生的交接。若之前的输入已提交而当前源交接失败，则整个回调失败，不输出该包也不重试提交旧输入。报告阶段及设备错误，绕过正常 flush 进入 fatal 清理。正常 destroy 分别统计未提交的 slot 和后端已受理而尚未交包的尾部，重建时从空状态开始。
6. **跨卡启动准备。** 生产候选同 DLL 的 on/off 及 off/on 交叉均在关闭准备时观察到 437–453 ms 首次填充和 20 帧编码跳过；开启时为 0–15 ms 且动态帧序通过。创建时间纳入比较。保留一次普通临时 NV12 纹理上传与 event 等待，完成后释放；不取得 VPL 表面、不提交假帧、不改 PTS、不保留常驻资源。event 轮询上限 2 秒，上传和驱动调用本身仍无严格上界。准备失败使创建失败。相同交叉工具留在 experiments，生产没有开关。具体电源、驻留或驱动机制尚未分离。[候选证据](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/cross-adapter/production-candidate.md)
7. **移除实验控制。** `STAGE_ORDER` 的实例序号、其他环境变量、三模式选择、故障注入、逐帧 marker/直方图、文件输出全部留在实验目录。保留低成本的每实例计数和错误阶段足以验证停止边界。源 COM 缓存的失效、数值复用与设备丢失风险需要另做同目标 A/B。

## Risks / Trade-offs

| 风险 | 处置与验收依据 |
|---|---|
| 首次上传阻塞数百毫秒，之后长期回放可能掩盖首 GOP 损失 | 冷进程和同进程重建都记录启动请求、create、第一次上传、首包、首 GOP 的 skips 与恢复。候选已完成同 binary preparation on/off 交叉，计入创建成本后采用一次临时纹理准备；继续核对正式候选的首包与内容。 |
| 单槽消费会推迟当前源纹理归还，Map 或驱动调用可能长时间阻塞 | 记录实例和故障阶段，对复现的长尾分解 acquire/Map/upload/submit；不通过主动丢输入换取更好计时。必要时另案比较时序。 |
| 一次保存/重启通过不能覆盖长回放、并发输出或设备异常 | 分别测独占重建、共享停一方、真实前端事件和完整脚本代表性保存；对无法安全复现的设备丢失等区分注入覆盖与实机覆盖。长时/整机工作另行协调。 |
| 质量差异干扰性能归因 | 日常配置按用户 ICQ 直传；比较传输时固定目标及有效参数。跨卡整体配置的码率、质量和图形帧率分别报告。[参数指南](../../../../docs/guides/rate-control.md) |

## Migration Plan

研究 PR 保留实验补丁和冻结产物身份。生产代码扩展既有 texture ID。直接更新仍有价值的隔离配置及工具，清理废弃项。后端硬件矩阵继续直接输入平面；宿主测试将并发、divisor、缺失卡与共享输出转到统一入口。记录实际加载文件与 SHA-256。按工程证据及维护者实际使用验收更新文档，届时同步正式规格（包括 VPL 规格开头的历史“普通帧”表述）。
