# 统一 HEVC 入口与跨卡 Staging 工程候选 · 2026-12-12

生产源码 `0d4f4b9`，Release DLL SHA-256 `AEACE3CAF71BC3CE18C1F82017854A9DCB63E39B41D6C91B3090654FEFF21EDB`。本机候选包保存在 `_sandbox/baseline-review/candidate-0d4f4b9/obs-qsv-multiadapter/`。下文原件目录均相对于 `_sandbox/baseline-review/`。各 Portable 进程实际加载 `plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll`，逐进程查询模块路径并对文件计算 SHA-256。隔离安装和包中的两份 locale 与源码一致。[构建与部署](../../guides/build-and-test.md) · [测试入口与命令](../../../tests/integration/README.md)

本机为 OBS 33.0.3 x64、Windows build 26300.9974、i5-14600K。B580 驱动 32.0.101.9261 承担 OBS 渲染，UHD 770 驱动 32.0.101.7095。系统 HAGS 开启，OBS 枚举 B580 为 Enabled、UHD 为驱动不支持。工程候选的短测采用动态合成内容。真实 Time Spy 配对使用另一 DLL，冻结同卡为 `75df7f7` / `9AF41D81BD5A7B8FD0C1489643A701E548F51853CCEA4754433612EA15D8524F`，冻结跨卡为 `82b4d12` / `E854548A25A50BFC7208AF0A51A48C0E4BE4BDCE7D25FAB97473329BAE01D7FC`。历史 −4.10% 对应后者与同期官方 B580 的一次配对。[同卡验收](../same-adapter/08-same-adapter-texture-architecture.md) · [跨卡工作负载及复现](09-cross-adapter-delivery.md)

## 入口、交接与失败

候选只注册 `obs_qsv_ma_hevc_texture`。无已存设备时预选可识别、支持 HEVC 的渲染 GPU。已指定设备按保存身份解析。宿主验证设置 JSON 序列化、重新读取并应用属性，覆盖无视频初始化、渲染卡初选、显式 UHD 和失效键。核对实际绑定、共享编码器、官方 QSV 与插件同 mix 同时编码、分别先停任一方。divisor=2 的有效帧间隔、VBR/CQP、参数边界、BGRA 输出无活动 NV12、CPU 缩放及高位深/HDR 拒绝均有宿主检查。原件 `candidate-host-persistence.log`。Release CTest 2/2 通过。[入口取舍](../../adr/0004-hevc-entry.md) · [宿主](../../../tests/integration/obs_host_test.cpp)

同卡只打开当次共享纹理并在 keyed mutex 内向内部编码表面发出 GPU copy。跨卡通过源适配器独立 device/context 持有一个 READ staging slot，首回调存入 PTS，下一回调先消费再复制。只在 ReleaseSync 成功后发布 key。目标取得 VPL surface 后才 Map 源；填充结束即 Unmap，再进入 EncodeFrameAsync、BUSY 处理和 packet FIFO。每帧打开共享对象及核对身份的成本值得在同目标上独立测量；缓存需要证明数值复用和失效条件。阻塞 Map 与驱动调用没有端到端超时保证。[模块与像素所有权](../../architecture.md)

双卡硬件探针覆盖复用同一 handle、变化的当次 key/PTS、首回调无包、错误 key 超时、未初始化后端、错误 owner/array/几何/usage。前帧已受理后当前源 handle 失败，检查无包、无新 key、后续无法重新提交。模拟 VPL 表面覆盖 Locked、非零 crop 起点、Map 失败、pitch 太小、缺 UV、Unmap 失败，并计数提交、Unmap 与 Release。真实 ReleaseSync 硬失败和设备移除只审查代码状态转移，未通过破坏驱动或硬件注入。Acquire 仅接受 S_OK；失去锁所有权、提交失败或释放失败会报告错误并走 fatal 清理。原件 `candidate-layouts.log`。[探针](../../../tests/staging_delivery_tests.cpp) · [表面及后端故障测试](../../../tests/unit_tests.cpp)

## 布局和可见像素

硬件探针对 B580、UHD 各生成三份独立平面输入，对 UHD 另生成三份 Staging。CQP 23，以横纵和时间均变化的 Y/UV 图案生成 24 帧，平面输入的 stride 分别为宽 +32、+64；Staging 使用实际 Map pitch，UV 起点为 pitch × 源存储高度。无须补齐的目标原生整面上传，需补齐者 Map WRITE 复制有效区域并填充色度对及边缘。每次独立 drain 均返回 24 帧、PTS 集合正确、DTS 递增。Staging 用 25 次回调消费 24 帧，末槽留一帧。全部会话关闭后活动数为零。

九份 HEVC 全部以 FFmpeg 软件解码。按 `ffmpeg -v error -xerror -i input.h265 -pix_fmt nv12 -f hash -hash sha256 -` 核对整个解码序列。每种尺寸固定目标 UHD 后，两种输入的完整可见像素一致。原始样片和 `decoded-hashes.json` 保存在 `candidate-layouts/`。

| 独立表面尺寸 | UHD 两条路径的解码 NV12 SHA-256 |
|---|---|
| 2560×1440 | `79829cf1328ff9a465f759d1a82cfceea09fe74c4a8ea27b0340be0422a46fce` |
| 1920×1080 | `27c3fcfaed3df2afc9c92636caf0c26ae2c5f58c08b2306ddbadd4ec48ddd754` |
| 1918×1078 | `2f9f861ad9544790a5e97136930e477eb7abe102f24abb71b808bdc5d8f39738` |

## 启动与一次性准备

较早候选 `production-cross/` 的五个文件均通过完整解码、四轨和时间戳离线检查，首个文件的颜色标记跳过一个阶段，其余四个通过。未准备的 `production-mover-final/` 也完成移动和重启，首次填充 438 ms、首实例跳过 20 帧，首文件标记失败。因而仅检查文件可解码或缓冲区已重新启动会漏掉首段内容损失。

继报告 09 的独立原型交叉后，在候选源码上仅加入按实例控制准备的补丁。两个新进程各进行两次 5 秒录制，每次请求前静置 5 秒，控制 DLL 恒为 `62A21F7EE763FCFA98818276DEA13EB43067FE5CBE6FE407D8CF4C2CA9C58860`。四份文件均可完整解码且四轨、时间戳通过。每个 OFF 样本均未通过严格标记门槛。原件 `preparation-10c/`、`preparation-01/` 含两次的 `result.json`、OBS 日志和文件。`preparation-10/` 在工具依赖处中止，`preparation-10b/` 关闭时尚在录制收尾，均未用于此表。[补丁](../../../experiments/cross-adapter/production-preparation-control.patch) · [顺序 10/01 的复现脚本](../../../experiments/cross-adapter/run_production_preparation.py)

| 实例顺序与准备 | 创建 ms | 首次填充 ms | 创建起点至首包 ms | 首段现象 |
|---|---:|---:|---:|---|
| 10 第一，开 | 117.706 | 15 | 279.405 | 标记通过，未报编码 skip |
| 10 第二，关 | 118.118 | 437 | 671.628 | 20/305 skip，标记失败 |
| 01 第一，关 | 114.507 | 453 | 694.320 | 20/302 skip，标记失败 |
| 01 第二，开 | 122.419 | 0 | 285.997 | 标记通过，未报编码 skip |

候选据此在跨卡实例创建期间对目标设备一张临时普通 DEFAULT NV12 纹理上传灰色像素、发送 event 并等待完成。进入回调前释放临时资源。该操作不取得 VPL 表面、提交假帧或改变 PTS。event 轮询上限 2 秒，UpdateSubresource 等驱动调用自身可能阻塞。首次填充使用 GetTickCount64，0 ms 表示计时分辨率内。没有证据分离驱动、电源和驻留各自的贡献。未来若测得其他目标准备成本过高，可在相同设备/输入上复核。生产 DLL 没有交叉开关。

`candidate-request-clock/` 在同一台机器以毫秒本地时钟记录 WebSocket 发送前时间，与 OBS 首包日志对齐。新进程首次录制、同进程独立回放、最后重建录制的请求至首包约 **280、264、286 ms**；插件 create 起点至首包分别为 279.075、263.293、261.512 ms。三次首包均为 PTS 0 关键帧，整套五文件检查通过。控制实验的 `request_to_return_ms` 仅计异步 WebSocket 回执。

## Portable 录制、共享和完整 Mover

同一候选包、动态 testsrc2 和每八帧变色标记、60 FPS、SDR NV12、ICQ 28、四轨 AAC、Hybrid MP4。UHD 1440p 有效参数为 TU4、LowPower ON、AsyncDepth 4、LookAheadDepth 0、GOP 120、GopRefDist 3。各组独立录像、独占保存、共享录制、停录制后再保存、最后停缓存重建录制共五个文件，经 `ffprobe`、逐轨完整解码、音画时长、时间戳、变化 Y/U/V 和严格标记次序检查。统计窗口为每组最后一次 15 秒动态录像。

| 原件目录 | 目标及协商/解码尺寸 | 15 秒输出帧数 | 渲染失约增量 / 编码跳帧 |
|---|---|---:|---|
| `candidate-same/` | B580 2560×1440 | 897 | 0 / 0 |
| `candidate-cross1440/` | UHD 2560×1440 | 900 | 0 / 0 |
| `candidate-cross1080/` | UHD 1920×1080 | 902 | 0 / 0 |
| `candidate-cross1918/` | UHD 1916×1078（请求 1918×1078） | 902 | 0 / 0 |

各组 3 次 encoder 销毁均记录 `backend_tail=6`，跨卡每次另有 `source_tail=1`。前者是 VPL 已受理数减交 OBS 的包数；后者是仍等待下次回调的源输入。共享期间只创建一套资源。OBS destroy 没有向已停止输出补包的通道，独立 drain 的验证另见布局探针。

`candidate-mover-prepared/` 使用完整、未修改的 Smart Replay Mover v2.21.1，脚本 SHA-256 `561b2a2638ef7ff216d094aadb3363a42b2fbddf76158ce1467023b76e3b1083`。WebSocket 发起首次启动、两次保存及最终停止；脚本负责实际移动、按大小等待、请求停止、STOPPED 后等 500 ms 重启并在 2 秒后验证。观察脚本只记录事件。关闭声音、通知、缩略图、自动启动与应用识别，目标文件夹固定。回放上限 18000 秒 / 9999 MiB。[脚本与事件依据](09-cross-adapter-delivery.md#frontend-replay-events-on-the-frozen-cross-adapter-dll) · [完整脚本验证工具](../../../tests/integration/run_smart_replay_mover.py)

事件依次为 `STARTED, SAVED, STOPPED, STARTED, SAVED, STOPPED, STARTED, STOPPED`。两次移动后均由脚本确认 active，未进入 retry 或 safety timeout。两文件 29,827,996 / 38,691,212 字节，604 / 784 视频包，视频长 10.067 / 13.067 秒，四轨音频各长 10.048 / 13.056 秒，标记 76 / 98 次，逐轨解码及次序均通过。三次 create 至首包 310.431 / 270.180 / 252.048 ms，首包均为 PTS 0 关键帧。accepted/delivered 分别 795/789、982/976、190/184。

相同 +15 秒静置点，进程句柄 1926→1928、私有内存 507.2→539.9 MiB、线程 65→57；进程正常退出，OBS 报告 1 个未释放分配，同卡短测也有该退出报告。三实例的这些观测不足以归因或外推长期增长。复审 52 轮工具时发现其末次 +15 秒曾与 warmup 当下比较；现同时保留两个端点的 +5/+15 秒数据，用 +15 对 +15 计算增量。`idle-sampling-check.log` 的两轮短检查验证了采样、解码和正常退出。完整的候选与纯净对照仍待协调。完整脚本的两次小文件覆盖补足此前事件近似实验；零等待 WebSocket 和此次真实脚本有不同停止顺序。大文件移动、接近缓存上限、长期循环、游戏负载中的候选表现及维护者日常验收仍开放。优先用相同静置和纯净对照复核长期资源，再依据实际症状决定是否另约整机配对。[工程复审与历史边界](10-staging-baseline-review.md)

## 隔离工作区收尾

已清理当前 Portable 中五个旧 Raw 试验配置（B1Clean、P1ArcReview、P1FinalLegacy、P1GuiReview、P1Test）、对应的废弃场景与七个跟现用场景哈希相同的 `.bak`。可复用工具直接建统一入口配置。历史构建层移除三份经校验重复的 DLL，旧 Portable 的重复部署层另移除三份 DLL 及相应同哈希 locale；两个历史构建目录清掉 19 个可重建 `.obj`，并清理旧 PR 正文草稿和一次性迁移脚本。三轮布局探针的输入按尺寸和完整 SHA-256 核对，每种尺寸保留一份原始 NV12，清理 24 份完全相同的生成输入（2,254,349,952 字节），各轮编码输出及日志保留。探针现按尺寸只写一次输入。独立冻结安装及其媒体、日志、trace、事件原件、早期 VPL 探针样片保留。两个 Time Spy 冻结 DLL 已在清理后复核哈希。`candidate-0d4f4b9/` 单独保留测试通过的候选包，以免下一次构建覆盖。
