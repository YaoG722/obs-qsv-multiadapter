# 07 · Time Spy 高负载回放预演（2026-12-11）

## 决策和范围

本机 1440p60 高负载回放优先官方 B580 QSV。工程基线仍可用于后续开发；两个插件配置均未通过实际使用性能评估。每种有效条件各一轮；足以暴露录制失败，对跨运行方差、游戏总体收益和画质等价性尚无估计。技术路线讨论保存在 [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。

## 条件与原始产物

分析时源码 c162c0906474c13dc65eacdca33b7e274b12e604。Portable 插件顶层 DLL SHA-256 为 8162F5F4C175EFA4B889273B39BF391962ADCA4601B5589137C98A213E511512，与[工程验收](06-p1.1-architecture-assessment.md)一致；目录深处另有历史副本，本次进程日志只列模块名。OBS 33.0.3，Windows build 26300.9974，i5-14600K，Arc B580 渲染（驱动 32.0.101.9261、HAGS enabled）；UHD 770 驱动 32.0.101.7095，日志标示此适配器不支持 HAGS。普通完整 Time Spy，3DMark 2.32.8919。OBS 有效组均管理员、同一全屏游戏采集、D3D12 shared texture capture、2560×1440 原尺寸、60 Hz NV12 Rec.709 limited、HEVC Main ICQ 28、TU4、2 秒 GOP、2 B 帧。Advanced profile 选择 Hybrid MP4、四轨 AAC、回放 18000 秒/9999 MB；实际保存由 replay buffer 的 FFmpeg muxer 写入 MP4。回放保存与连续 Hybrid MP4 写盘负载有区别。官方记录 Texture、normal latency、11 surfaces、4 tasks、API 2.17；插件 GPU 绑定日志分别为 B580 API 2.17 和 UHD 770 API 2.15，两者协商 LowPower ON、AsyncDepth 4、无 LookAhead、GopPicSize 120、RefDist 3。官方日志未核实全部驱动生效值。同设置可比较用户体验，无法隔离实现、输入路径和驱动内部行为。

本地根目录 `_sandbox/timespy-pilot-1432/`：

- `3DMark-results/` 的 A、B、B-Tray、C、D 命名包；Result.xml 为官方成绩，product-info-level.log 包含每个 workload UTC 开始、事件及 FPS 时间序列，RawMonitoringData.json 也保存拼接的采样点。原始归档含设备及授权信息，仅保存在本机。
- `B/` 为有效未隐藏组，`B-min/` 为有效系统托盘组，`C/` 和 `D/` 分别为插件同卡和核显。各自有回放 MP4 与逐秒 UTC stats.jsonl。首次非管理员 B 无有效捕获（总分 14828），单列 Capture-Failed；taskbar_discarded 不是有效托盘组。
- `official/config/obs-studio/` 与 `plugin/config/obs-studio/` 保存 profiles、场景、日志及可用 profiler。官方托盘日志 15-24-02，插件 C/D 共用 15-40-03；D 第一条 renderSkippedFrames=3865、outputSkippedFrames=0。全程以各输出停止摘要复核。HWiNFO 的 hwinfo.csv 为本地 UTC+8，日期与时分秒按日期类型解析，约两秒一次。官方托盘五分钟有 150 点，最大间隔 2.017 秒（有过共享锁警告）。PresentMon 列未附逐条 PID。

|条件|总分 / 图形分|GT1 / GT2 FPS|全程 render / output skip|
|---|---:|---:|---:|
|A 无 OBS|15032 / 14905|97.32 / 85.31|—|
|B 官方，窗口可见|14678 / 14561|94.41 / 83.87|0 / 0|
|B-Tray 官方|14823 / 14718|95.85 / 84.44|0 / 0|
|C 插件 B580 托盘|13760 / 13585|87.97 / 78.33|3865 / 8351|
|D 插件 UHD 770 托盘|14057 / 13968|90.64 / 80.39|4253 / 0|

## 同一场景进度的性能损失

以各 workload 的 startTime.utcTime 加 events.msSinceStart 确定 WORKLOAD_STARTED 至 COMPLETED，仅采用区间内正值 FPS。以场景相对时间分一秒桶，对各桶取时间序列样本中位数；C、D 分别与 B-Tray 配对，在 GT1 的 58/58、GT2 的 73/73 个完整秒均较慢。下表 FPS 分位为采样值的经验分位；约 40 ms 一点，无法还原单帧 P99 或排除额外长帧。各秒共享同一轮负载，不能充当独立重复试验。两张卡均呈持续吞吐损失，图形分较官方托盘低 7.70% / 5.10%。

|组 / 阶段|采样 FPS P10 / P50 / P90|OBS 错过渲染时隙 / 总时隙|输出 skipped / total 增量|B580 D3D / copy %|B580 板功耗 W|UHD 媒体 %|
|---|---|---:|---:|---:|---:|---:|
|官方 GT1|85.9 / 93.6 / 107.8|0 / 3425|0 / 3425|97.8 / 0|191.3|0|
|官方 GT2|63.4 / 90.0 / 102.9|0 / 4327|0 / 4327|98.2 / 0|191.6|0|
|C GT1|78.8 / 86.1 / 99.5|1443 / 3426|2239 / 2415|98.2 / 1.4|181.2|0|
|C GT2|58.5 / 83.3 / 95.2|2376 / 4327|2082 / 2159|98.5 / 1.1|181.5|0|
|D GT1|81.0 / 88.2 / 101.4|1683 / 3426|0 / 3425|98.0 / 0.8|182.3|43.9|
|D GT2|59.4 / 85.7 / 97.6|2524 / 4327|0 / 4329|98.2 / 0.5|183.0|46.5|

OBS 取事件窗内首末观测之差（边缘不足约一秒）；硬件列取窗内中位数，各 GT1 有 29 点，GT2 有 36–37 点。三组两个图形段 B580 频率中位均为 2900 MHz。数据支持高渲染利用率下路径成本不同，缺少持续核心降频的迹象。copy 引擎占比很小仍可有昂贵的依赖等待；利用率不测同步延迟。D 的核显 750/700 MHz 与绑定日志一致。OBS CPU 中位官方 1.1/1.3%、C 0.8/0.6%、D 0.7/0.8%；低占用可与线程等待或调度延迟并存。没有线程 ready/wait 栈、逐引擎队列或精确进程级逐帧 trace，无法证明 CPU 调度、带宽或 VDENC 饱和。CPU 测试窗 C/D 的 render 增量仅 0/2。两个图形段的内窗合计已覆盖各组约 99% 的渲染错过时隙。D 在图形段实际约 49% / 58% 时隙未按时绘制，全程 21.6% 被轻负载时间稀释。

## 输出缓存、回放和 profiler

obs-websocket GetStats 直接取 obs_get_lagged_frames / total_frames 以及主 video_output 的 skipped / total。图形循环错过节拍时按经过的帧间隔累计 count，在 total 加 count、lagged 加 count−1。普通帧在图形线程 stage、map 前一 staging surface，再交给 video_output；视频线程同步调用消费者。默认缓存 6 项。缓存无空位时延长末项 count 并累计 skipped，消费重复项时计入输出 skipped。普通输入或 GPU 引用从完全空闲开始时会重置输出计数，纹理输出另有 texture skipped 的记账入口。两计数作用域及分母不同，不可相加。D 的进程渲染计数继承 C，停止摘要则只计本轮。详见 [obs-video.c](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c)、[video-io.c](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/media-io/video-io.c)、[WebSocket 统计映射](https://github.com/obsproject/obs-websocket/blob/e28f84975984340e84fc4879cfc05741cc0afde1/src/utils/Obs_ObjectHelper.cpp)。

C 在 UTC 07:44:18 至 07:44:29，output total 12709→15533、skipped 5500→8167。约 11 秒处理 2824 个输出时隙，强烈支持此前累积的重复项正在被消费。编码延迟的记账时刻可晚于实际拥堵。GT2 内 2082/2159 也不能解释成硬件编码器丢了 96% 的提交。D 零输出跳帧说明缓存消费跟得上已经交付的内容；上游错过的画面不会因此恢复。

ffprobe 核对官方托盘/C/D 三份回放均为视频加四轨音频，视频时长 641.350 / 342.033 / 327.550 秒。已有两个运动片段的 180 包 PTS 规则。缩小解码图像比较，C 的两段仅 19/24 个变化（含首帧），D 为 180/180。进一步以回放起点近似对齐 GT1 开始后约 30 秒、GT2 后约 40 秒，取媒体偏移官方 462/545、C 132/216、D 147/231 秒，各 180 帧。FFmpeg scale=160:90,signalstats 的 179 对相邻帧中，亮度平均绝对差恰好为零的数量为官方 0/17、C 134/156、D 0/0。C 的严重停滞有直接录像证据。D 的哈希变化可能只代表微小重建差异，也可能来自真实运动；亮度差随场景变化。短段无法测全程独立源画面数，也不能用阈值直接反推出有效 FPS。

官方托盘退出 profiler 为整次进程聚合，obs_graphics_thread 执行 P99 1.448 ms、max 14.786 ms；output_gpu_encoders P99 1.408 ms。C/D 日志结束在 D 停止回放，未保存对应的退出 profiler，不能给当前 Time Spy 编造 download_frame 或 VPL 各阶段分位。研究 06 的并发/空闲回读差异提供诊断方向。C 同卡也严重退化，跨卡传输无法单独解释；移至核显可解除输出消费拥堵，但两组都有图形线程失约。现有数据不能在 OBS 回读、跨设备同步及插件消费端之间分配耗时比例。画质/体积比较应在运动帧交付可比后再做，当前文件大小混入了重复画面的可压缩性。

## 下一次有区分度的诊断

优先在独立 Portable 会话做一次同条件配对：维持**同一官方纹理回放**、同一活跃场景/捕获、托盘、四音轨及参数，唯一开关为主 canvas 上的轻量 raw consumer。此设计保留真实输出与音频/合成时钟，可直接估算在官方路径上增开 CPU 帧交付的边际成本。它同时跑官方编码，不能直接估计单独 raw 路径的绝对成本；若交互难以解释，才补充仅捕获与仅 raw 两组。两端均先确认没有其他 raw consumer。新数据与历史官方轮作合理性核对，若接近运行间波动才反序重复。

obs_add_raw_video_callback(NULL, callback, ctx) 在当前 OBS 正好经 start_raw_video 与普通编码器连接到相同输出机制；前提为主 mix 的原尺寸原生 NV12、divisor 1，与编码器没有额外缩放/转换。隔离诊断模块的回调只递增计数及取时间戳，抽查两平面指针/stride，不复制、不持有帧、不逐帧打印；退出时用相同 callback/ctx 注销后再销毁上下文。先用短合成场景验证回调激活、递增、解绑后停止、官方仍用 Texture，结束时正常退出保存 profiler。实际负载前共同确定 GT 范围和启动时机。对比阶段 render/total、游戏 FPS 及 stage/download profiler；能记录分段计时时优先按 workload 窗口，而非整进程聚合。接口见 [obs.c](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs.c) 与 [普通编码器连接](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c)。

若简单消费者即重现大幅渲染失约，优先定位 OBS staging/map、图形队列等待与负载余量；这仍不能单独解释 C 的输出拥堵。若增量小或只解释部分现象，下一次只测 C/D 有差异的消费端：采样 GetSurface、Map、copy、Unmap、异步提交、BUSY、首任务 SyncOperation 和整回调，记录持续时间分布、队深、线程与时间戳，用输出缓存的记账延迟解释相关性。若仍有无法解释的长帧，再采目标 PID 的 PresentMon 或短段 ETW/GPU 调度 trace。纹理传输、D3D12、扩缓存、调高优先级均需独立收益和风险依据。正式新负载等待维护者确认。
