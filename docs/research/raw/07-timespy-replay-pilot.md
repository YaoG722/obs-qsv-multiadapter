# 07 · Time Spy 高负载回放预演（2026-12-11）

> 后续结果见[同卡验收](../same-adapter/08-same-adapter-texture-architecture.md)和[跨卡基线复审](../cross-adapter/10-staging-baseline-review.md)。下文的开发顺序记录当时的判断。

> **维护者后续决策（2026-12-11）：** 本文的实测数据、原始索引和因果边界继续有效。下文关于“普通帧 staging/Map 优先”的判断适用于定位已测 raw 路径，**不再代表项目开发主线**。当前应先建立合理的同卡纹理输入与官方 QSV 性能基线，再研究高效跨卡交付；见 [AGENTS.md](../../../AGENTS.md)、[当前设计](../../../openspec/changes/archive/2026-12-11-p1-1-architecture-assessment/design.md)、[Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。维护者确认：当前环境原版 OBS B580 QSV 在 HAGS 开启时此前编码过载已解决，这是本机使用事实，具体修复机制未知；不主张所有设备/版本普遍修复。此历史故障不是项目目标或当前研究任务，仅在常规实现与性能分析不足以解释新异常时作为深层排障背景。保留后文早期分析的历史语境，不要求复现旧故障或继续追查修复来源。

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

## 诊断对照与合成验证（PR #2 复审后）

要回答“无需任何编码器时，开启原尺寸 NV12 交付能否重现图形性能损失和 OBS 渲染失约”，采用 **E 仅捕获、F 同一捕获加空 raw 消费者**。 两组都运行 OBS、维持相同场景、音频、托盘状态和探针 DLL，关闭录像、直播、回放及虚拟摄像头。E 仍绘制主画布；F 额外启用输出纹理处理、NV12 转换、staging、前一 surface 的 map、视频缓存和消费者调用。差值涵盖这整条路径，单次配对无法分摊 GPU copy、map 等子阶段。原先建议的官方纹理回放叠加 raw 仅适合研究混合工作流：当 gpu_active 成立，Windows 上选择 encode 转换纹理、专用 staging surface 和单通道，raw 同时活动还会让 queue_frame 走纹理复制；两条输出均会增加 video_output total。混合模式不作为纯 raw 的成本估计。[上游渲染分支](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c#L445-L578) · [计数实现](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/media-io/video-io.c#L626-L658)

[实验模块](../../../experiments/raw-delivery/raw-delivery.cpp)仅在隔离副本加载，启动时由子进程环境 QSV_MA_RAW_PROBE=capture 或 raw 选组。FINISHED_LOADING 时检查 obs_video_active 为假及主画布尺寸/格式/色彩/帧率。F 调 obs_add_raw_video_callback(NULL, ...) 使用主 mix 原生格式和 divisor 1，仅检查两平面、步幅与递增时间戳，无像素复制或逐帧日志，退出时同步解绑。[上游 raw 注册](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs.c#L3111-L3151)

**已实测的短合成场景。** 从预演 official 副本另建隔离 Portable 33.0.3，两次独立进程使用 PilotB、P1Auto 的 TestColor、窗口隐藏至托盘。WebSocket 查到同一活动场景、源 active/showing、四项输出均关闭；D3D11 日志确认 HAGS enabled。五秒 WebSocket 窗内两组 renderTotal 增量均 300、renderSkipped 均 0；E/F 的 outputTotal 增量分别 0/300，outputSkipped 均 0。整次模块活动区间 E 为 317 个时隙、0 回调，F 为 316 个时隙、315 回调、0 个无效交付；两者在注销阶段 obs_video_active 均为假。F 的进程 profiler 出现 stage_output_texture / download_frame，P99 分别 0.014 / 0.007 ms，E 无对应项。两次均正常退出。这只验证开关有效及色源条件；正式轮必须另外核实成功 hook 到 Time Spy、源持续 active/showing。原始日志在本机 `_sandbox/raw-pair/portable/config/obs-studio/logs/` 下的 16-42-38 和 16-42-49，profiler 同名。复现使用 OBS 33.0.3 的 libobs 和 frontend/api 头文件，以 MSVC x64 /O2 /LD 编译实验 cpp，链接匹配版本的 obs.lib 和 obs-frontend-api 导入库。部署于副本 plugins/raw-delivery/raw-delivery.dll；标准启动参数 --portable --multi --minimize-to-tray，通过子进程环境选择 E/F。历史测试安装不作修改。


## 正式 E/F 配对（2026-12-11）

按复审建议，实际测试用纯捕获 E 对纯 raw F，而不是纹理编码加 raw。两轮均为完整 Time Spy、管理员 Portable OBS、同一 TimeSpy 场景/游戏捕获配置、隐藏到托盘；录像、回放、直播、虚拟摄像头关闭。HWiNFO 从 16:47 连续记录。E 的 OBS PID 23728、F 的 PID 28916，均由各自新启动器收尾；F profiler 和 E profiler 均在正常退出时写入。运行中的模块路径由 Get-Process.Modules 按 PID 核验为隔离 Portable 的 raw-delivery.dll，两轮实际加载时 SHA-256 均为 5CFD915A22ECEB8F0E6CA6CA9FDEF12C8696D6F1FEC39C29CC9557CF5F5D8DCC。之后按提交的构建说明从相同源码复建成功；PE 时间戳使新 DLL 文件哈希不同，因此这里记录的是每个测试进程实际加载映像的哈希，而不是事后重建件的哈希。游戏捕获日志确认两轮均成功建立 D3D12 shared texture capture；GT2 开始后约 8 秒才再次成功 hook，但该段其余时间有成功记录。该边缘缺口应保留在解释中。

3DMark 成绩原件已复制到 E/F 子目录。E SHA-256 7407A5243721BCB9F730E10631CA76180BEF4DCD4254693A25590C7200693408；F SHA-256 4DAC52EA2D936D9093B7D67A86F91C07AFD07A69C96A0BB075438EE5AD298FC3。成绩、窗口统计如下。FPS 分布以 3DMark workload UTC 事件确定的有效区间及 RawMonitoringData 时间点计算，约每 40 ms 一点；OBS 窗口为同区间首末 WebSocket 样本差。GPU 分数和相对变化比整轮综合分更适合此图形工作负载。

|条件 / workload|3DMark 图形 FPS 均值|时间序列 P10 / P50 / P90|OBS 渲染跳帧 / 时隙|OBS 输出跳帧 / 时隙|
|---|---:|---:|---:|---:|
|E 仅捕获 GT1|96.06|86.54 / 94.34 / 108.37|0 / 3484|0 / 0|
|E 仅捕获 GT2|84.60|63.41 / 90.05 / 102.94|0 / 4328|0 / 0|
|F 空 raw GT1|92.06|82.93 / 89.55 / 103.45|1584 / 3424（46.3%）|0 / 3425|
|F 空 raw GT2|81.07|60.47 / 86.12 / 98.59|2573 / 4323（59.5%）|0 / 4324|

E 总分 14877、图形 14747、CPU 15665，紧邻此前官方托盘组 14823 / 14718 / 15453。捕获-only 没有出现明显增量损失。F 总分 14270、图形 14133、CPU 15101。相对 E，图形分低 4.16%，总分低 4.08%；GT1/GT2 平均 FPS 低 4.16% / 4.17%，时间序列中位数低 5.08% / 4.37%。纯 raw 在没有任何编码器时重现图形吞吐下降及大量 OBS 渲染错过。已足以改变排查优先级，无需为确认“raw 路径能够产生严重影响”重复完整矩阵。CPU 子分也低 3.60%（15665→15101），单轮配对且测试总分受其他变量影响，不能据此断言 raw 回调的 CPU 成本；这应作为观察记录而非归因。

回读 profiler 为这个差异提供了阶段证据。E 退出时 profiler 的 obs_graphics_thread P99 1.322 ms，未注册普通帧回调，无 download_frame 项。F 的 obs_graphics_thread P99 51.549 ms、最大 77.385 ms，仅 78.05% 执行低于 16.667 ms；gs_context P99 50.554 ms。其子阶段 render_video P99 0.161 ms、render_convert_texture 0.062 ms、stage_output_texture 0.015 ms、gs_flush 0.735 ms，而 download_frame P99 50.487 ms、最大 76.609 ms。OBS 33.0.3 的 download_frame 对前一张 staging surface 调用 gs_stagesurface_map。于是长尾集中在已拷贝 staging surface 的 map/交付阶段，符合等待 GPU staging 结果的解释；profiler 本身没有拆出等待具体发生在驱动、GPU 队列还是 map 实现，故根因是强证据支持的定位而非已证明的底层单一原因。F 视频线程 P99 0.007 ms，最终 raw 回调 19727 次、无效帧 0、渲染累计 19728/错过 4199，注销后 video inactive。空 callback 处理速度、OBS 视频缓存消费并非当前显著瓶颈。

两轮图形 workload 的 HWiNFO 每轮约 29–38 个有效点。B580 D3D 引擎瞬时使用率中位 97.6%/98.0%（E）与 97.8%/97.7%（F），核心时钟均为 2900 MHz；板功耗中位 E 140.6/140.2 W，F 137.3/136.4 W。性能下降、功率、温度及软件/硬件限制旗标均未触发。B580 D3D 引擎已高度繁忙，F 并没有以提高频率或功耗表现为更高工作量，复制引擎中位仅 0.9%/0.6%。因此不能把损失简单归为显卡降频或 copy 引擎吞吐饱和；在繁忙 GPU 上等待 staging 同步仍是合理机制。HWiNFO 约两秒一次采样，只反映整机/引擎指标。PresentMon 列并未按 PID 导出，3DMark 的成绩包 FPS 序列是游戏性能主证据。CPU busy 平均约 10.6–11.4 ms、GPU busy 约 11.2–11.6 ms、GPU wait 约 0 ms，均为低频聚合量，无法排除短时驱动/调度等待。

### 阶段性工程判断

纯 raw 已在游戏图形段产生与插件试验同类的约 4% 吞吐损失和 46–60% 渲染失约，且普通编码器没有启动。因此普通帧交付机制这一整段工作足以造成当前症状，应先研究 OBS stage/map/readback 在繁忙渲染 GPU 上的长尾与其调用线程语义。插件 VPL 后端不是该症状的必要条件。F 输出跳帧为零不代表已交付视频质量，因为这是空消费者。与此同时，本试验不说明实际录制中 raw 与纹理消费者并存的交互，也不能量化 VPL 对游戏性能的额外边际成本。历史 C 同卡 B580 的输出队列积压仍是独立的第二个问题；需在输入路径改善后，再用 VPL 分段计时解释。当前证据足以确定研究顺序，不能单独批准纹理共享、换图形 API 或移除 OBS 普通帧路径等架构方案。

## Intel Arc / HAGS 历史过载问题与 E/F 回读结果（2026-12-11）

本节将用户补充的历史背景与 E/F 诊断证据并列记录。它们具有相邻的性能症状，但证据不支持把它们归结为单一根因。

### 历史报告和官方回应

- **外部问题记录，不是受控测试。** Intel GPU 社区 Issue [#940](https://github.com/IGCIT/Intel-GPU-Community-Issue-Tracker-IGCIT/issues/940) 于 2025-01 报告 B580 在 OBS 中出现过载及跳帧，报告涉及当时的 B580 驱动、Windows 11 和多种使用情境。讨论中显卡任务管理器引擎归属一度有分歧，用户样本包含桌面捕获、不同游戏、编码格式和源配置，不能单独判定是编码单元饱和、OBS 渲染失约还是驱动调度问题。
- **可核对的 Intel 人员陈述。** Issue #940 的 Intel 工程师在 2025-08-25 表示，驱动 32.0.101.7026 含“应能解决或至少大部分缓解”该问题的改进，并请求用户按实际配置测试。2025-09 至 10 月同一讨论仍报告个别游戏/配置有渲染或编码滞后，也有另一位用户称只在叠加摄像头源时触发。Intel 工程师称观察到游戏标题差异，最后关闭该支持 Issue 时说明其当前测试条件下没有复现，并称其他 OBS 问题由其他票据跟踪。这里没有公开内部缺陷单、代码差异或特定修复说明。
- **对本机现状的含义。** 用户近期观察到新版 OBS、Windows 和驱动上的官方 B580 QSV 明显改善，和“驱动后续确有相关改进”相符，但不能据此判定本机变化来自哪一个组件，也不能把社区 Issue 的单配置结果等同本机复现。用户报告的当前版本变化是重要观察，仍缺少在旧/新软件组合受控对照。

### OBS 33.0.3 路径契约及提交历史

固定源码基准为 OBS `33.0.3` commit `f2aa9ce69caa7239ef26660b5889de4f53d9880e`。`libobs/obs-video.c` 的普通帧路径以两张 texture/staging surface 轮转；`render_video` 完成当前帧后，`output_frame` 对上一张 staging surface 调用 `gs_stagesurface_map`，然后把映射数据同步交给 `output_video_data`。D3D11 实现最终调用 `ID3D11DeviceContext::Map(..., D3D11_MAP_READ, 0, ...)`，flags 为 0，没有 `D3D11_MAP_FLAG_DO_NOT_WAIT`。因此这个 API 调用允许等待资源可读，且 profiler 的 `download_frame` 覆盖的是其上层调用墙钟时间。它不能说明等待具体来自 GPU 执行、copy 依赖、驱动调度或 CPU 线程被抢占。两张 surface 的轮转给 GPU/CPU 留出一帧级流水间隔，但不保证前一张 surface 到 Map 时已完成。

`obs-qsv11` 在渲染适配器支持且编码器接受纹理时，`encode_texture2` 把共享纹理交给其 QSV texture encoder；多适配器等条件下 `obs_qsv_create_tex` 会 reroute 到普通帧 encoder。P1 E/F 的空 raw consumer 同样启用了普通帧交付，且无编码器，因而 raw 路径足以产生所见损失。它没有运行 VPL 后端，也没有测得编码提交、VPL Map/copy/sync 的边际成本。

OBS 33.0.3 仍在检测到 HAGS 时记录状态；在启用 `USE_GPU_PRIORITY` 的构建中，D3D11 device 初始化仍将 GPU priority 设置限定为非 Intel vendor。该条件可由固定源码 `d3d11-subsystem.cpp` 的 655–660 行及 blame 核对。相关优先级逻辑源自 2019 年代码，2023 年调整为 HAGS 开启时使用 HIGH scheduling class；本次检索未发现近期为 Intel 移除此排除条件的提交。构建是否实际定义 `USE_GPU_PRIORITY` 还取决于 `GPU_PRIORITY_VAL`，而且此 OBS CMake 变量与当前 E/F 中未独立核实的二进制编译选项有关。因此不能把 Intel 优先级排除写成当前机器实际调度参数已确定，更不能将其认定为回读长尾的根因。

上游 OBS 提交历史中有两项与背景相关但不足以解释改善的变更：`7f94906d5`（合入 2025-03）为 Battlemage 且 oneVPL 2.13+ 的 CBR 调整 buffer 与 WinBRC 参数；这和本机 ICQ HEVC Time Spy 测试条件不同。`7a870fd92`（2024-06）修正多厂商系统的 MFX implementation index 映射；它影响设备选择正确性，不是已知的高负载调度修复。对固定 `obs-video.c` 回读调用、QSV texture callback 及可检索的 33.0.3 上游历史，没有发现可直接说明本机最近改善的 OBS 侧修复。该结论限于该仓库源码和公开历史，不能排除 Windows、显示驱动、Intel runtime 或未公开修复。

### E/F 现象与原因边界

**实测事实。** 2026-12-11 两轮完整 Time Spy 的 E 仅捕获、F 捕获加空 raw callback。F 相对 E 图形分下降 4.16%，GT1/GT2 平均 FPS 各下降约 4.16%/4.17%，OBS 渲染分别错过 46.3%/59.5% 时隙，输出跳帧为零。F 的 `download_frame` P99 为 50.487 ms、最大 76.609 ms；render conversion、staging 和 flush 的 P99 均小于 1 ms。E/F 各一轮，时间序列采样不是独立重复样本。

**强证据支持的定位。** 空 callback 在 CPU 上开销极低，而回读阶段占据 OBS 图形线程的长尾；因此 GPU staging 数据交付路径足以复现症状，且阻塞出现在插件 encoder 调用之前。它使优先调查普通帧 staging/Map 合理。它不能将长尾唯一归于 Map 的内部实现，因为 `download_frame` profiler 还受调用线程调度影响，且 F 与 E 的差异包含 OBS 开启 raw 路径后的完整行为。

**未证实的关系。** 历史 B580 “encoder overload” 报告涉及 OBS 滞后、源合成、媒体引擎利用率解读、驱动和特定游戏，属于更宽的端到端症状。E/F 的零编码负载证明插件 VPL 不是 raw-only 症状的必要条件，但没有测试官方纹理 QSV、官方 QSV fallback 与 raw-only 在相同新版本/负载下的边际区别。历史报告与本机 raw-only 回读长尾可能共享 GPU/驱动调度压力，也可能是不同阶段的独立故障。

### 局部改善与异步交付可行性

当前局部方案的主要成本是等待时点和等待所在的线程。`D3D11_MAP_READ` 对 staging resource 的 Map 是同步 CPU 可见性边界；OBS 已用独立 surface 并延后到下一次循环 Map，但繁忙设备仍可产生长尾。盲目增加 staging 深度或改成 NOWAIT 并不自动降低总成本：这会改变队列积压、丢帧/重复帧策略、内存驻留和时间戳语义，若持续消费速率低于生产速率，等待只会移位或缓存继续增长。当前 repo 的 E/F 也未给出一个可证明安全、维持固定延迟的局部参数调整。

OBS 公开 texture encoder callback 提供潜在的插件内局部试验入口，但不等于可直接复用的异步 raw 回读 API。插件可在 D3D11 render callback/graphics context 内复制纹理到其拥有的 staging ring，并由专用线程稍后 Map；若该线程 Map 尚未完成的资源，仍会阻塞，但不再直接卡住 OBS graphics thread。工程上需要明确 callback 纹理寿命与锁键协议、在 OBS graphics context 内提交 copy 的接口、线程间 fence/query 同步、ring 满时的有界背压和帧丢弃政策、PTS/DTS、设备销毁与重置、同卡/跨卡绑定以及和其他 encoder 的共存。D3D11 immediate context 通常不是任意线程并发使用的对象；把 Map 移到工作线程前必须确认图形设备锁/上下文契约，不能简单跨线程调用。OBS 自己的普通 raw 输出仍会同步回读，所以仅添加 texture encoder 不会关闭现有 raw 路径；必须确认 encoder 被路由为纯 texture consumer 且没有 raw consumer 共存。此设计可能把等待从 OBS graphics thread 移走，但不会消除 copy、资源依赖或总 GPU 工作。

另一种局部上游改进是保留 OBS 当前两面 staging 轮转，但增加非阻塞完成查询，在 surface 未就绪时做有界重试/丢帧。它需要上游改变 raw-frame 交付契约和缓存/跳帧统计，并处理两面都未完成的连续过载。它不会适合作为独立插件的内部补丁，也可能以更高的 render/output cadence 失配或视频丢帧换取游戏帧时间。只有 ETW/GPUView 或专门的 event/query 实验确认 Map 等待的含义、完成延迟分布和可用空隙后，才能判断其价值。

### 当前技术判断与后续验证边界

1. 保留 OBS 普通帧与 oneVPL 内部 surface 的已验收工程基线，不据 E/F 直接重写数据通路。现有差异首先使 OBS 普通帧路径成为诊断优先项；VPL 后端的额外成本仍需和稳定的输入交付基线分开测。
2. 官方 QSV 的近期改善具有外部历史依据，但准确修复层级未知。当前数据支持“实际表现改善”，不支持“已确认由 OBS 某次提交修复”或“已经证明 Intel/HAGS 问题消失”。Intel 历史公开 issue 的 32.0.101.7026 改进说明与 OBS 固定版本中未见同期 Intel priority / readback 修复，提示驱动侧是一个合理候选，不是因果证明。
3. 之后若实际负载再现问题，低成本首选是从 E/F 同一隔离 Portable 保留原配置，按日志确认实际 path、加载模块、编码器是否进入 texture/raw fallback，并开启 OBS profiler；辅以 HWiNFO 引擎指标。仅在能区分 Map/GPU 队列/CPU 调度时追加短 WPR/WPA 或 GPUView trace。比较官方 QSV texture、官方 fallback、插件 raw 时，必须将渲染设备、编码设备、输出格式、同一场景和其它 raw consumers 列明。
4. 不重复完整 Time Spy 或资源 soak。若未来决定实现异步插件交付，先用 OBS 33.0.3 公开 texture callback 在隔离 Portable 中验证纹理锁/同步和单帧交付，再做短硬件/端到端配对；若考虑修改 OBS raw staging 则独立提出契约、丢帧策略及上游维护成本。真实游戏/3DMark 复测仍需先与用户确定条件。

关键上游与外部来源：

- [OBS 33.0.3 普通帧 staging/map 路径](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c#L409-L442) · [readback 和帧交付调用](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c#L586-L613) · [D3D11 staging Map 实现](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs-d3d11/d3d11-subsystem.cpp#L2863-L2872)
- [OBS 33.0.3 D3D11 HAGS 与 Intel priority 条件](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs-d3d11/d3d11-subsystem.cpp#L435-L460) · [GPU priority 限定为 non-Intel](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs-d3d11/d3d11-subsystem.cpp#L645-L660)
- [OBS QSV texture fallback 选择](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/obs-qsv11.c#L836-L892) · [QSV texture callback](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-qsv11/obs-qsv11.c#L1240-L1288)
- [OBS Battlemage CBR 参数调整提交](https://github.com/obsproject/obs-studio/commit/7f94906d5f76d01e0f599f724462edb7bcae0824) · [OBS 多厂商 implementation index 修复](https://github.com/obsproject/obs-studio/commit/7a870fd9231286ee7af6eceb22a2a865675b07da)
- [Intel GPU Community B580 OBS 过载报告及 Intel 工程师后续回应](https://github.com/IGCIT/Intel-GPU-Community-Issue-Tracker-IGCIT/issues/940)

### 原始数据与遗留项

- 本轮 Portable、stats、OBS 日志和 profiler 均在 _sandbox/raw-pair/portable/、E-20261211-164732/、F-20261211-165924/。E/F 成绩包分别在对应目录，HWiNFO 连续 CSV 为 _sandbox/raw-pair/EF-hwinfo.csv。
- 原始成绩包包含系统信息，仅留在隔离目录；提交文档只记录必要的脱敏指标、hash 和测试条件。HWiNFO CSV 已覆盖 E/F 和之后的空闲时段；记录仍在运行，因此文件长度与末尾样本会继续变化，原始文件保留在 sandbox，不提交仓库。
- HWiNFO 记录文件仍由 HWiNFO 占用并继续更新，停止记录后才得到最终文件大小。OBS PID 23728 与 28916 已各自正常退出。不要根据进程名终止其他实例。
- 当前建议优先围绕 OBS 普通帧 stage/map/readback 做小范围源码定位与最小可行实验，再决定是否需要有界优化及回归。真实编码下的交互成本、最终解决策略仍待验证。相关长期数据通路权衡见 [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。
