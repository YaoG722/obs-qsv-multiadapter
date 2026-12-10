# Tasks

## 1. 隔离构建与 OBS 33.0.3 Portable 沙箱准备

- [x] 1.1 在 `_sandbox/obs-portable/` 部署官方 OBS Studio `33.0.3`（`f2aa9ce69`）Portable ZIP，准备好对齐 `33.0.3` 的 `libobs` 头文件与导入库（`obs.lib`）及固定版本 `_refs/libvpl`（`ec718e8ede859f16d29c3cdeba3a3025031bc83d`），确认 Portable OBS 独立运行且不读写 `%APPDATA%\obs-studio`
- [x] 1.2 创建根 `CMakeLists.txt`（独立构建 `obs-qsv-multiadapter.dll`，静态链接 `intel/libvpl` 2.x，动态链接 `obs.lib` 与 Windows 系统库）及最小骨架文件，验证 CMake + Ninja + MSVC 干净编译，并检查 DLL 导出符号、导入表、CRT 依赖及 `data/locale/*.ini` 打包结构

## 2. 模块级 VPL 运行时与物理适配器三层解析 (`adapter-selection`)

- [x] 2.1 实现 `src/vpl-runtime.hpp/.cpp`：单模块级固定过滤 `mfxLoader`（`HARDWARE + 0x8086 + VIA_D3D11`，初始化后永不修改过滤条件）、互斥锁同步的枚举与 `CreateSession(implIdx)`（索引绑定至该 loader 快照，拓扑变更需重启 OBS）、基于 `DeviceLUID`（校验 `LUIDValid != 0`、有效 BDF 与 VPL 2.x 内部显存能力）和 DXGI 的物理去重发现及持久化键生成
- [x] 2.2 实现严格顺序的三层设备解析（先检 Tier 1 精确硬件身份再判 Codec 支持；Tier 2 先按去重物理 `LUID` 统计同型号数量再判唯一卡是否支持 Codec，绝不以 Codec 过滤掩盖同型号多物理卡歧义；Tier 3 显式报错）、非 OBS 渲染卡默认预选（`enum_graphics_device_luids` 不可用/视频未初始化时的确定性回退）及 `obs_data_has_user_value` 持久化辅助逻辑，并编写独立单元测试覆盖全部路径（含精确卡不支持 Codec、同型号双卡歧义、多实现同 LUID 去重、视频未初始化回退）
- [x] 2.3 在本机双卡环境运行适配器发现冒烟测试，验证枚举仅返回去重后的 Arc B580 与 UHD 770 两张物理卡（排除 `GameViewer` IDD 虚拟副本与 Basic Render Driver），且在 B580 渲染场景下默认预选 UHD 770

## 3. 现代 VPL 2.x HEVC 编码后端 (`vpl-hevc-encoding`)

- [x] 3.1 实现 `src/vpl-encoder.hpp/.cpp` 会话绑定与分路径生命周期：每实例独立创建 `ID3D11Device`/`ID3D11DeviceContext`（`D3D11_CREATE_DEVICE_VIDEO_SUPPORT` + `SetMultithreadProtected(TRUE)`）、双向绑定核验（反向查 D3D11 LUID + 检查 `MFXVideoCORE_SetHandle` / `QueryPlatform` / `QueryVersion`）、RAII 部分初始化/重试清理、区分普通停止 / `m_fatalError` 快速销毁（不二次 60s 等待、不冗余 drain）/ 独立测试 `Drain()`，并通过 **>= 25 轮包含实际编码帧与返回值/非零包长校验的重复启停测试** 验证句柄与静置内存平稳
- [x] 3.2 实现 HEVC SDR NV12 参数配置与有界协商：`CBR`/`VBR`/`CQP`/`ICQ`、`TU1`–`TU7`、`keyint_sec`（`0`->240）、`bframes`（含 `0/2/3` 与 `MFX_B_REF_PYRAMID`）、`low_power`（`auto`/`on`/`off`）、`latency`（`ultra-low` 下 `AsyncDepth=1`、`low`、`normal`）、仅针对配置错误的干净关闭再重试逻辑、拒绝 `MFX_WRN_PARTIAL_ACCELERATION` 或静默 RC/Codec/格式/分辨率变更、SDR 色彩 VUI、无条件设置 `IdrInterval=1`、分别缓存 `VPS`/`SPS`/`PPS` 与 `repeat_headers`（`RepeatPPS=ON` + 按缺失项逐一补齐且保持 `AUD -> VPS -> SPS -> PPS` 顺序）
- [x] 3.3 实现 `MFXMemory_GetSurfaceForEncode`（含超时/背压检查）+ `Map(MFX_MAP_WRITE)`/`Unmap`/`Release` 按 Y/UV 独立 `linesize` 与 VPL `Pitch` 拷贝、`CropW`/`CropH` 对齐、`DataOffset`/`DataLength` 读取、`BufferSizeInKB * 1000 * max(1, BRCParamMultiplier)` 初始化与仅在空闲槽位扩容的 `MFX_ERR_NOT_ENOUGH_BUFFER` 保护、有界 FIFO 待发包队列与独立输出缓冲、统一 `(status, syncp, input_accepted)` 状态机与剩余 60 秒无进展预算（`IN_EXECUTION` 不算进展且保护在途槽位）、90 kHz PTS/DTS 换算（含 `frame_rate_divisor`）；编写单元测试验证 `59.94 fps` 与 B 帧负初始 DTS 换算、解码序 DTS 单调与 1:1 PTS、缓冲扩容边界、AUD 安全 IDR 注入及剩余预算/致命清理逻辑
- [x] 3.4 在本机双卡环境运行严格后端验收矩阵（**全部测试严格校验所有 VPL 返回值、非零 `DataLength` 及独立解码**）：覆盖 Arc B580 与 UHD 770 两卡、全部 4 种 RC（`CBR`/`VBR`/`CQP`/`ICQ`）、默认 `CBR` + `LowPower`/LookAhead 协商后实际生效值、`bframes=0/2/3`、`latency=ultra-low (AsyncDepth=1)/low/normal`、非整数帧率（`59.94 fps`）与缩放分辨率、跨 >= 2–3 个 GOP 的 `repeat_headers`（验证从第 2/3 个 IDR 起独立解码及 AUD 顺序完好）、以及错误状态/正常停止/重启行为

## 4. OBS 33 插件集成与隔离端到端验证 (`obs-plugin-integration`)

- [x] 4.1 实现 `src/plugin-main.cpp`、`src/obs-hevc-encoder.cpp` 及 `data/locale/{en-US,zh-CN}.ini`：注册 `obs_qsv_ma_hevc`（不声明 `OBS_ENCODER_CAP_PASS_TEXTURE` 与 `OBS_ENCODER_CAP_DYN_BITRATE`）、实现 `get_video_info` 显式请求 `NV12`（允许 `libobs` 转换 8-bit SDR 格式，并清晰报错拒绝 10-bit/16-bit/HDR 输入）、将首次自动预选 GPU 写入配置持久化键并在 UI 中以 `[Unavailable] ...` 保留失效已存键（防 `modified_callback`/默认值覆盖）、对齐官方默认参数并明确记录 create-time `repeat_headers` 边界
- [x] 4.2 将构建产物部署至 `_sandbox/obs-portable/plugins/obs-qsv-multiadapter/`，在 HAGS 开启下启动 Portable OBS 33.0.3，验证模块加载、locale 显示、**同进程同时开启官方 `obs-qsv11` 与 `obs_qsv_ma_hevc` 双路编码并分别干净关闭**，以及 OBS 正常退出无崩溃且卸载日志干净
- [x] 4.3 在 Portable OBS 33.0.3 中完成端到端功能与契约验证（HAGS 开启、B580 渲染 + UHD 770 VDENC 编码，结合 GPU 引擎活动与 OBS 日志核实真实硬件归属）：
  - 分别验证 **Recording（`mp4_output` / Hybrid MP4）** 与 **Replay Buffer（`replay_buffer` / `obs-ffmpeg-mux`）**（`2560×1440@60` NV12 HEVC `ICQ`/`CBR` + `VBR`/`CQP` smoke、4 音轨），使用独立解码/容器工具核对可播放性、音画同步、解码序 DTS 单调与 1:1 PTS、与原生 `obs-qsv11` 对照正常停止尾部帧序号/PTS、以及回放重启后的首个关键帧
  - 验证 **Recording + Replay Buffer 共享同一 `obs_qsv_ma_hevc` 实例并发运行**，停止其中一方不破坏另一方输出
  - 验证首次预选写入 profile JSON 持久化、已选设备不可用时明确报错不静默换卡且保留原键、10-bit/HDR 输入明确报错，以及异常停止后正常重启编码
- [x] 4.4 在单个 Portable OBS 33.0.3 进程中执行稳定性压测（对齐 `vpl-hevc-encoding` 规范）：完成 **>= 50 轮连续启停与 Replay Buffer 保存/重启循环**并与未加载本插件的纯净官方 OBS 33.0.3 同条件对照复测，叠加至少一段受控连续 1440p60 实际负载录制与回放，验证 **0 编码过载跳帧**（记录时长、OBS 统计及实际帧序号，明确区分渲染丢帧、OBS 原生停止尾部与编码跳帧），并记录暖机后及停后静置的句柄数（按内核对象类型分解、区分上游 OBS 33.0.3 基线与插件零增量）、存活线程数与静置私有内存趋势，确认无持续单调泄漏

## Workflow follow-up

- 完成全部 P1 任务并验收通过后，按需决定是否推进 P1.5（P010/HDR10、ROI、AVC/AV1），并在完成 OpenSpec 归档后经用户确认 Squash Merge 至 `main`。

## 5. 独立复核修订

- [x] 5.1 保存基准 SHA、双卡 GetHandle 探针及所有权证据；移除生产回读，构建并验证两张目标卡的绑定、编码和启停。
- [x] 5.2 验证生效的有符号设置、合法高码率与默认值；逐项拒绝高位深 SDR、8-bit HDR 和未知 PTS/DTS，覆盖正常 B 帧负 DTS。
- [x] 5.3 采样错误显式失败，区分 80 轮观察与验收；验证 MP4 全轨时间戳、逐轨时长和解码，以及合并握手数据与优化模式下的隔离门禁。
- [x] 5.4 在 Portable GUI 保存首次预选并重启核对；记录制品、严格校验和复审状态。
- [x] 5.5 收尾核查活动录制期间直接关闭 OBS：插件与官方 x264 均显示同一 OBS 输出确认框，确认后完成封装并以 0 退出；将此前测试工具未处理确认框的 15 秒超时记录为测试操作限制，不归因于插件阻塞。
- [x] 5.6 核对空 `recordEncoder.json` 的旧 profile 路径、OBS 统计字段语义及优化模式验证器；持续录制同时断言编码跳帧、输出总帧数，并单独报告渲染跳帧。
