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

## 诊断对照与合成验证（PR #2 复审后）

要回答“无需任何编码器时，开启原尺寸 NV12 交付能否重现图形性能损失和 OBS 渲染失约”，采用 **E 仅捕获、F 同一捕获加空 raw 消费者**。 两组都运行 OBS、维持相同场景、音频、托盘状态和探针 DLL，关闭录像、直播、回放及虚拟摄像头。E 仍绘制主画布；F 额外启用输出纹理处理、NV12 转换、staging、前一 surface 的 map、视频缓存和消费者调用。差值涵盖这整条路径，单次配对无法分摊 GPU copy、map 等子阶段。原先建议的官方纹理回放叠加 raw 仅适合研究混合工作流：当 gpu_active 成立，Windows 上选择 encode 转换纹理、专用 staging surface 和单通道，raw 同时活动还会让 queue_frame 走纹理复制；两条输出均会增加 video_output total。混合模式不作为纯 raw 的成本估计。[上游渲染分支](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-video.c#L445-L578) · [计数实现](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/media-io/video-io.c#L626-L658)

[实验模块](../../experiments/raw-delivery/raw-delivery.cpp)仅在隔离副本加载，启动时由子进程环境 QSV_MA_RAW_PROBE=capture 或 raw 选组。FINISHED_LOADING 时检查 obs_video_active 为假及主画布尺寸/格式/色彩/帧率。F 调 obs_add_raw_video_callback(NULL, ...) 使用主 mix 原生格式和 divisor 1，仅检查两平面、步幅与递增时间戳，无像素复制或逐帧日志，退出时同步解绑。[上游 raw 注册](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs.c#L3111-L3151)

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

### 原始数据与遗留项

- 本轮 Portable、stats、OBS 日志和 profiler 均在 _sandbox/raw-pair/portable/、E-20261211-164732/、F-20261211-165924/。E/F 成绩包分别在对应目录，HWiNFO 连续 CSV 为 _sandbox/raw-pair/EF-hwinfo.csv。
- 原始成绩包包含系统信息，仅留在隔离目录；提交文档只记录必要的脱敏指标、hash 和测试条件。HWiNFO CSV 已覆盖 E/F 和之后的空闲时段；记录仍在运行，因此文件长度与末尾样本会继续变化，原始文件保留在 sandbox，不提交仓库。
- HWiNFO 记录文件仍由 HWiNFO 占用并继续更新，停止记录后才得到最终文件大小。OBS PID 23728 与 28916 已各自正常退出。不要根据进程名终止其他实例。
- 当前建议优先围绕 OBS 普通帧 stage/map/readback 做小范围源码定位与最小可行实验，再决定是否需要有界优化及回归。真实编码下的交互成本、最终解决策略仍待验证。相关长期数据通路权衡见 [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。
