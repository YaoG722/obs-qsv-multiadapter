# 统一 HEVC 入口与跨卡 Staging 生产基线 · 2026-12-13

维护者于 2026-12-13 接受首个可靠生产基线 `34ed8af435d6be9f38a8d0610558fb1c784fe96b`（下称 `34ed8af`），由 PR #6 合入 main。Release DLL SHA-256 `E7615B13F47F0517C067784A9F42166A06EB3F84FBD4A43B144A1737561758F9`。本机目录为 `_sandbox/baseline-review/candidate-34ed8af/obs-qsv-multiadapter/`。见[验收结论](#验收结论)、[最终候选复核](#最终候选复核)及后续实测。下列首次工程验证及启动准备交叉保留当时的构建身份。

## 首次工程候选

生产源码 `0d4f4b9`，Release DLL SHA-256 `AEACE3CAF71BC3CE18C1F82017854A9DCB63E39B41D6C91B3090654FEFF21EDB`。本机候选包保存在 `_sandbox/baseline-review/candidate-0d4f4b9/obs-qsv-multiadapter/`。下文原件目录均相对于 `_sandbox/baseline-review/`。各 Portable 进程实际加载 `plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll`，逐进程查询模块路径并对文件计算 SHA-256。隔离安装和包中的两份 locale 与源码一致。[构建与部署](../../guides/build-and-test.md) · [测试入口与命令](../../../tests/integration/README.md)

本机为 OBS 33.0.3 x64、Windows build 26300.9974、i5-14600K。B580 驱动 32.0.101.9261 承担 OBS 渲染，UHD 770 驱动 32.0.101.7095。系统 HAGS 开启，OBS 枚举 B580 为 Enabled、UHD 为驱动不支持。工程候选的短测采用动态合成内容。早期 Time Spy 配对使用各自冻结的 DLL，冻结同卡为 `75df7f7` / `9AF41D81BD5A7B8FD0C1489643A701E548F51853CCEA4754433612EA15D8524F`，冻结跨卡为 `82b4d12` / `E854548A25A50BFC7208AF0A51A48C0E4BE4BDCE7D25FAB97473329BAE01D7FC`。历史 −4.10% 对应后者与同期官方 B580 的一次配对。[同卡验收](../same-adapter/08-same-adapter-texture-architecture.md) · [跨卡工作负载及复现](09-cross-adapter-delivery.md)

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

相同 +15 秒静置点，进程句柄 1926→1928、私有内存 507.2→539.9 MiB、线程 65→57；进程正常退出，OBS 报告 1 个未释放分配，同卡短测也有该退出报告。三实例的这些观测不足以归因或外推长期增长。复审 52 轮工具时发现其末次 +15 秒曾与 warmup 当下比较；现同时保留两个端点的 +5/+15 秒数据，用 +15 对 +15 计算增量。`idle-sampling-check.log` 的两轮短检查验证了采样、解码和正常退出。此时完整的候选与纯净对照仍待协调。完整脚本的两次小文件覆盖补足此前事件近似实验；零等待 WebSocket 和此次真实脚本有不同停止顺序。大文件移动、接近缓存上限、长期循环、游戏负载中的候选表现及维护者日常验收仍开放。优先用相同静置和纯净对照复核长期资源，再依据实际症状决定是否另约整机配对。[工程复审与历史边界](10-staging-baseline-review.md)

## 隔离工作区收尾

已清理当前 Portable 中五个旧 Raw 试验配置（B1Clean、P1ArcReview、P1FinalLegacy、P1GuiReview、P1Test）、对应的废弃场景与七个跟现用场景哈希相同的 `.bak`。可复用工具直接建统一入口配置。历史构建层移除三份经校验重复的 DLL，旧 Portable 的重复部署层另移除三份 DLL 及相应同哈希 locale；两个历史构建目录清掉 19 个可重建 `.obj`，并清理旧 PR 正文草稿和一次性迁移脚本。三轮布局探针的输入按尺寸和完整 SHA-256 核对，每种尺寸保留一份原始 NV12，清理 24 份完全相同的生成输入（2,254,349,952 字节），各轮编码输出及日志保留。探针现按尺寸只写一次输入。独立冻结安装及其媒体、日志、trace、事件原件、早期 VPL 探针样片保留。两个 Time Spy 冻结 DLL 已在清理后复核哈希。`candidate-0d4f4b9/` 单独保留测试通过的候选包，以免下一次构建覆盖。


## 最终候选复核

2026-12-12，`34ed8af`，使用上文同一 OBS、系统、驱动和 HAGS 配置，`windows-release`、MSVC 14.52.37025、固定版本 OBS/VPL。原件在 `_sandbox/baseline-review/final-quality/`。构建包、冻结包、隔离部署和宿主、同卡 Portable、Mover、跨卡资源短测进程实际加载文件的哈希与本文开头一致。两份 locale 按源码核对。构建现会在只改 locale 时更新包内文件。

- 设备所有权按 COM 对象核验。同卡目标、跨卡目标以及跨卡源 texture/context 的 owner 地址相同时直接通过。地址不同再对两端查询 canonical IUnknown；不同 D3D device 即使位于同一物理 GPU 也不能混用。GetDevice 取得的引用在检查后释放，VPL 的原生 handle 只在拥有 surface 引用期间借用。实机负例覆盖同卡不同 device；同一对象返回不同接口地址的情形由 COM 契约覆盖，本机未观察到该现象。[COM 身份规则](https://github.com/MicrosoftDocs/win32/blob/215331f9a813328460cc1f0573581da2df1b7a68/desktop-src/com/rules-for-implementing-queryinterface.md) · [VPL 原生资源契约](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h#L727-L746)
- OBS 33.0.3 由实际 mix 决定 NV12 texture 可用性；普通帧转换回调的结果只在 raw consumer 分支使用。移除了该回调、普通帧格式列表、旧启动文案，以及会使实际码控与属性选择不一致的隐藏 `cbr` 覆盖。后端继续接收独立 Y/UV 平面。渲染卡不能作为默认 HEVC 目标时，提示用户选择 GPU。宿主配置负例含遗留 `cbr=true`、无效 ICQ、CQP 下无效 bitrate，分别核对所选模式的生效范围。[OBS 编码输入分支](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs-encoder.c#L375-L385) · [NV12 mix 创建条件](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/obs.c#L148-L163)
- 收敛了源 key 临界区，Acquire 成功至 Release 之间只执行非抛出的 D3D copy，Release 成功后发布 key。移除已无调用方的目标 Unmap guard 分支和一份重复的设备枚举辅助实现。遇到 DXGI 枚举硬错误或 VPL 描述枚举异常时终止并报告，避免持续递增索引和用不完整结果解析设备；不支持描述格式的单个实现仍可跳过。此错误分支由源码复核，双卡正常枚举由宿主与独立探针覆盖。[VPL dispatcher 的枚举结果](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/libvpl/src/mfx_dispatcher_vpl_loader.cpp#L1355-L1392)
- reader 原先在本次源交接成功前已计入前一输入产生的包。移除该重复计数，OBS 成功交包处继续记录 delivered。公共后端只在返回状态与 sync point 相符时计入 accepted，并按补入参数集后的实际大小检查 packet FIFO 字节上限。同卡非法 handle 提前失败也会清空 packet 输出。源端阻塞 Map、先消费旧槽、一次性启动准备和 OBS destroy 的尾部语义均沿用已有证据。源共享 handle 的数值重用及失效条件仍未建立，候选逐次打开并验证。具体调度或缓存收益宜用同一目标设备另行比较。

| 本轮隔离检查 | 结果与原件 |
|---|---|
| Release CTest 与 libobs 宿主 | CTest 2/2。宿主通过显式和失效选卡、同卡与官方 QSV 并发的两种停止顺序、共享、跨卡分频、码控、格式及缩放边界。`host.log`、`host-loaded.json`。 |
| 同源短帧序列与故障 | 九份 24 帧 HEVC 均完整软件解码，逐份 NV12 哈希与首次候选相同，三种尺寸的 UHD 平面输入和跨卡结果逐字节一致。错误 owner、key、布局、未初始化及前帧受理后的失败门槛通过。`layouts.log`、`layouts/decoded-hashes.json`。 |
| B580 同卡 Portable | 1440p60 动态录制、独占回放、共享及重建共五个文件通过四轨完整解码、时间戳和标记顺序检查。最后 15 秒窗口共 901 输出帧，OBS 渲染失约增量和编码跳帧均为零。退出计数为 1。`same.log`、`same/`。 |
| 完整 Mover v2.21.1 | 与上文相同的 1440p60、ICQ 28、四轨、18000 秒 / 9999 MiB 配置；两次实际保存、移动、停止并重启，脚本两次确认 active，无重试。两文件 29,947,419 和 38,801,345 字节，606 和 786 个视频包，四轨完整解码、时间戳和动态标记通过。三次 create 至首包为 291 / 269 / 271 ms，均为 PTS 0 关键帧；每实例 source_tail=1、backend_tail=6。`mover.log`、`mover/`。 |
| 资源工具短测 | 干净 x264 与 B580 → UHD 各两轮，每轮保存；四个文件通过解码。工具按进程检查模块，干净组结果为 null，插件组记录加载路径与 SHA-256。两组均正常退出。原件 `resources/{clean,cross}/` 含退出日志、身份与等时静置数据，逐轮 CSV 在其上一级。 |

两轮短测在第一轮与第二轮各静置 15 秒，干净组句柄 1876→1872、私有内存 260.0→260.0 MiB；跨卡组 1893→1890、279.7→280.2 MiB。该工具检查仅有一个测量间隔。独立 Mover 进程三次实例前后的 +15 秒样本为 1912→1916 句柄、505.4→535.4 MiB。退出时干净 x264 报告 2、跨卡短测及 Mover 各报告 1。OBS 输出的是 bmem 分配与释放的净计数，无法标识调用栈、字节数或 COM 对象；干净进程也可产生非零值。后续 52 轮对照及归因限制见下节。若发现候选独有的持续增量，再按资源类型归因。之后由维护者验收托盘游戏/显示捕获、较大回放移动与再次保存，按实际表现协调性能配对。本轮没有候选游戏或 Time Spy 分数。[OBS 退出日志](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/obs-main.cpp#L1104) · [bmem 计数](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/libobs/util/bmem.c#L99-L150) · [验收任务](../../../openspec\changes\archive\2026-12-13-integrate-cross-adapter-staging/tasks.md)

复现首次候选准备开关交叉时，以 `0d4f4b9` 为生产源码基点，并取本分支保存的实验补丁与脚本。补丁以仓库 LF 内容核对可应用。首次候选四组 Portable 的 20 份文件、同 DLL 的准备交叉以及报告 09 的 Time Spy 研究件均保留原归属。

## 固定候选的重复启停对照

2026-12-12，原件在 `_sandbox/baseline-review/final-quality/resources-long/`。沿用上文环境，两个进程日志均确认 B580 渲染及 HAGS 开启。使用 [Portable 工具](../../../tests/integration/run_portable_obs_suite.py) 的静态色块、1440p60、四轨、60 秒 / 512 MiB。每轮 active 后运行 0.3 秒，保存轮至少 1.3 秒，停后间隔 0.15 秒。第 1、10、20、30、40、50、52 轮保存。第 5 与 52 轮另作等时静置，以 +15 秒比较。

| 组别 | 句柄 | Event / Thread 句柄增量 | 存活线程 | 私有内存 MiB |
|---|---|---|---|---|
| `clean_52` 无插件 x264 | 1886 → 1963 | +42 / +43 | 47 → 39 | 257.5 → 263.7 |
| `cross_52` 固定候选 UHD 770 ICQ 28 | 1905 → 2029 | +89 / +43 | 47 → 39 | 280.9 → 291.6 |

两组日志各 52 次启动、52 次停止、7 次写入，14 份回放通过四轨、时间戳及完整解码。两个进程退出码均为 0，bmem 净计数均为 1。最初误传无效设备键，插件明确拒绝，等待 active 超时，`plugin_52` 只保留失败证据。保留已完成的纯净组，用已核验的 UHD 持久键在新进程单独运行同参数的 `run_soak_group`。纯净组运行时尚未记录请求重试，次数未知。跨卡组已加入请求记录，实载哈希符合上文冻结值，52 次均为跨卡，零启动重试。按本机请求与首包日志时钟配对，首轮 286 ms，范围 244–286 ms，中位 252 ms。首包均为 PTS 0 关键帧，source_tail=1、backend_tail=6，日志无编码跳帧报告。快速启停多数未覆盖完整 GOP，首段动态内容另见上文 Mover 验证。

**原 x264 句柄门槛失败。** 暖机后 47 轮恰多 47 个 Event，增量 +1.00/轮，超过 +0.10/轮。其余类型增量一致。两组静置私有内存分别增加 6.2 和 10.7 MiB，仅两个等时端点不能判定增长曲线。逐轮短间隔样本包含尚未回落的内存。此处未运行 Mover，不能解释其约 30 MiB 的增量。

### 纹理隔离

在 Portable 中分别运行候选同卡和临时空纹理编码器，12 轮无保存，第 2、12 轮等时静置。`same_12` 和 `empty_12` 均为即时 +30、+15 秒 +24，后者分解为 Event +18、Thread +8、IoCompletion −2。空纹理组只加载测试模块，无本插件，注册 PASS_TEXTURE，保留输入 key，按输入 PTS 返回占位包，不打开共享纹理、不调用 VPL，不用于媒体测试。原件含 `frontend.cpp`、构建命令、日志和 CSV。`silent` 与 `logged` 为 0.4 秒短间隔探针，其 JSON 静置字段不代表 +5/+15 秒。

另用纯 libobs、单轨、回放输出，比较第 5 到 15 轮的即时对象类型。空纹理、共享纹理加锁、再加 GPU 复制、候选同卡及候选跨卡均为 Event +10、Thread +10（`empty/share/copy/real/uhd` 源码和日志）。因此在 Portable 观察到的额外 Event 可在没有本插件时复现。具体分配点和前端相关条件仍未知，不能据此断言某个 OBS 函数或驱动泄漏。

### 52 轮纹理资源对照结论

在上述短探针之后，按同一 52 轮、暖机 5 轮、+5/+15 秒静置和 0.15 秒停间隔重新运行两组纹理路径。空纹理组使用无本插件的 `empty-probe.dll`，候选组使用固定 DLL `E7615B13F47F0517C067784A9F42166A06EB3F84FBD4A43B144A1737561758F9`。两组均 52 次启动、52 次停止、零启动重试。空纹理占位码流无法写入 Hybrid MP4，因此该组关闭保存，候选组仍按第 1、10、20、30、40、50、52 轮保存并验证。

| 组别 | +15 秒句柄 | 对象类型增量 | 存活线程 | 私有内存 | 退出 |
|---|---:|---|---|---|---:|
| `empty_texture_52` | 1886 → 2012（进程采样 +126，对象快照 +124） | Event +89、Thread +43 | 47 → 40 | 250.0 → 250.3 MiB | 0 |
| `candidate_texture_52` | 1906 → 2030（+124） | Event +89、Thread +43 | 47 → 40 | 278.9 → 291.9 MiB | 0 |

候选七份回放均通过四轨、时间戳和完整软件解码。两组的请求记录均为 52 次 active/inactive，候选组实载模块哈希正确。两组对象类型快照的增量完全一致。空纹理组 +15 秒进程采样为 +126，与随后单独获取的对象快照相差 2 个句柄。候选私有内存绝对值更高，端点差异为 13.0 MiB，但空纹理没有 VPL、编码表面和真实码流，不能用它判断这些固定占用的来源。结合前面的纯 libobs、共享纹理及 GPU 复制探针，本轮未发现候选独有的持续句柄或线程增长。上游 OBS 纹理路径的 Event 增长仍未归因，保留为证据边界。


维护者接受本轮资源生命周期结果。两次跨卡静置私有内存分别增加 10.7 和 13.0 MiB。现有端点无法证明或排除持续增长，后续结合日常使用观察。

## 2026-12-13 固定候选 Time Spy 同期配对

维护者依次运行默认 Time Spy 各一次。沿用[报告 09](09-cross-adapter-delivery.md)的管理员托盘、HAGS、B580 渲染、单独回放、1440p60 NV12 SDR、HEVC Main ICQ 28、2 秒 GOP、2 个 B 帧、四轨 AAC 和 18000 秒 / 9999 MiB。用[采集脚本](../../../experiments/cross-adapter/run_timespy.py)分别启动 A 官方 B580 Texture 和 B 固定候选（加 `--candidate`，实载 SHA-256 与上文一致）。B 绑定 UHD 770 Staging，协商 ICQ、TU4、VDENC、AsyncDepth 4、无前瞻、GOP 120、RefDist 3。原件在 `_sandbox/baseline-review/timespy/`，含两组成绩包、进程日志、模块身份、UTC 统计、回放、HWiNFO CSV 和本轮分析脚本 `check.py`。按本机 UTC+8 对齐，CSV 列序与历史批次不同。

| 项目 | A 官方 | B 候选 |
|---|---:|---:|
| 总分 / Graphics Score | 14690 / 14580 | 14128 / 14024 |
| GT1 平均 FPS | 93.67 | 91.25 |
| GT1 D3D12 共享纹理覆盖 | 全部 58.05 秒 | 全部 58.11 秒 |
| GT1 渲染失约 / 编码跳帧 | 0/3423、0/3423 | 0/3423、0/3423 |
| GT2 平均 FPS（覆盖不匹配） | 84.67 | 80.53 |
| GT2 实际捕获 | 无 | 第 42.70 至 73.08 秒 |
| 整段输出编码跳帧 | 5/16621 | 8/17470 |
| 回放秒数 / 字节 | 276.32 / 48,424,044 | 290.33 / 174,804,336 |

**有效同期对照为 GT1。** B 平均 FPS 低 2.58%。共同覆盖内 sampled FPS 中位数为 91.79 / 89.11。两组 HWiNFO 各 29 点，B580 频率中位数均为 2900 MHz。按回放启动日志估算 GT1 起点，各解码 3480 帧并缩至 96×54 灰度，相邻相同样本 12 / 10 对，均在开头 0.30 秒内。第 30–33 秒各 180 包，视频约 4.13 / 14.95 Mbps。短窗口和相同 ICQ 不足以比较等质量成本。

A 在 GT2 重复尝试挂钩但未成功，之后的成功发生在 CPU 测试。GT2 第 55–58 秒 A 的 179 对相邻亮度样本全部相同，B 为零。B 第 45–73 秒内渲染失约和编码跳帧均为 0/1621，回放约第 205.1 秒起的 1620 帧无相邻相同灰度样本。挂钩失败原因未知。**整轮 Graphics Score 差 −3.81% 只作记录**，GT2 没有共同捕获窗口，不能将此差值作为完整捕获的性能代价或单独归因于传输。两组整段渲染失约各 5、8 帧，计数变化均在图形窗口外，不能与编码跳帧相加。两份回放四轨、时间戳和完整软件解码通过，OBS 均正常退出。媒体可解码不保证捕获到游戏画面。

## 日常工作流实测（2026-12-13）

两次管理员 Portable OBS 33.0.3 均加载上述固定候选 `34ed8af`，主窗口隐藏至托盘。B580 渲染、UHD 770 Staging，1440p60 NV12、ICQ 28、GOP 120、参考间距 3，四轨 AAC、Hybrid MP4、18000 秒 / 9999 MiB。沿用日常音频设备及应用识别、捕获通知和自动启动设置，开启调试日志、禁用重复文件删除，媒体在隔离目录同卷移动。日常版 Smart Replay Mover v2.21.1 含额外捕获通知逻辑，SHA-256 为 `30704BBAFF92FC700575F2A481DAE1686BE62187A1EB72403E5D81B172505E03`。原件仅留在本地 `_sandbox/baseline-review/daily/`。

- 游戏采用 D3D12 共享纹理。首份 1,593,515,381 字节、1056.88 秒，开头约 223 秒在等待首次捕获。渲染失约及编码跳帧各 6 帧，计数均在首次挂钩成功前增加，之后至停止无新增。两项不相加。主进程私有内存采样峰值 2217 MiB，最终停止时约 429 MiB，包含回放缓存影响，未做等时静置比较。
- Alt+F10 至 SAVED 约 2.48 秒，随后约 1.01 秒按应用移动完成。脚本根据大小安排 7847 ms 延迟，STOPPED 至 STARTED 约 650 ms，再过约 1.88 秒确认 active。延时与停启间隔分开记录，无法由此确定两份文件之间的实际内容缺口。维护者反馈保存时轻微掉帧卡顿，其余正常。缺少游戏逐帧数据及同条件对照，无法归因。
- 同一进程再次通过 Mover 热键保存并重启成功，两次移动、零跳过，均确认 active，无重试。但首次切换显示器的脚本未选择设备，OBS 记录 DUMMY 0×0。第二份 93.37 秒回放约 2.78 秒起黑屏，排除其显示器捕获证据。
- 独立补测枚举并明确绑定唯一活动显示器，核验 DXGI 2560×1440 后切换。47.63 秒、31,496,775 字节，约 1.97 秒后出现有效画面，随后约 45 秒未检出持续一秒的冻结。移动、重启及 active 确认成功，未报告渲染失约或编码跳帧。两进程均正常退出。

三份文件均完成 FFmpeg 软件解码及四轨核验。音频每轨 PTS/DTS 步长均为 1024 个采样，视频 DTS 间隔均为 1/60 秒。游戏和补测文件按显示顺序仅最后一个 PTS 间隔为 3/60 秒，其余均为 1/60 秒。缩至 160×90 以 blackdetect 和 freezedetect（−50 dB、1 秒）筛查，游戏前段有静止和黑场，含约第 235–273 秒的低变化区间，未验证其来源。约第 479 秒以后未检出持续一秒的冻结。未覆盖五小时、接近容量上限、日常目标盘写入性能或所有场景下的游戏帧时间。

## 验收结论

维护者接受 Windows x64、OBS 33.0.3、HEVC Main 8-bit SDR NV12 下的同卡与跨卡实现。重点使用场景为 B580 渲染、UHD 770 编码的 1440p60 回放。52 轮资源对照、同期 GT1、实际游戏及补测的显示器捕获共同支持本次决定。GT2 无共同捕获窗口。保存时轻微卡顿留作观察，现有证据不足以归因于插件。维护者在验收后另行授权合并及归档。

- 阻塞 Map 和部分驱动调用没有严格的端到端等待上界。最终停止常见跨卡源槽余 1 帧、后端余 6 帧，OBS destroy 无法向已停止输出补包。真实设备移除、ReleaseSync 硬失败缺少实机覆盖。其他 GPU、驱动组合、HDR 和其他编解码格式超出本次结论。
- 继续关注等时静置私有内存、纹理路径共有的 Event 增长及大文件保存体验。若卡顿可复现，可对齐保存、移动和重启时间，并在同盘相近文件大小下对照游戏帧时间。不同 GPU 的同一 ICQ 可能产生不同质量、码率与实际缓存时长。
- 共同输入的质量与容量、现有复制和同步开销、公共后端、D3D12 共享资源与 Fence、VPL Import 可按价值独立推进，见 [Issue #3](https://github.com/YaoG722/obs-qsv-multiadapter/issues/3)。保留历次冻结件各自的测量边界。
