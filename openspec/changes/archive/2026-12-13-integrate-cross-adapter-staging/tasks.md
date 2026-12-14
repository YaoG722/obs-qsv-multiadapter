# 实施与验证

入口决策由维护者于 2026-12-12 确认，依据 ADR 0004 实施。

## 1. 设备选择与统一入口

- [x] 1.1 对齐 texture 属性预选、属性回调及创建逻辑。用无保存值、显式 UHD、已失效键、视频尚未初始化四种配置检查属性重开、保存和实际 LUID。直接更新有用的隔离配置及工具，清理废弃项。
- [x] 1.2 只注册既有 texture ID，按解析后的两端 LUID 选择交付，只有跨卡实例拥有源端 reader/slot；隔离日志核对同卡未创建跨卡 reader；无活动 NV12、CPU 缩放、HDR 及不可用源/目标给出可操作的错误。同步使用说明。
- [x] 1.3 保留后端独立双 stride 输入、边缘填充和同卡 GPU copy，Release、CTest、双卡后端样片通过。将宿主与 Portable 脚本中依赖旧 ID 的生产断言改测唯一入口，保留实际 divisor 时间戳、同卡动态解码、异常配置、码控和官方 QSV 同 mix 并发停一方的覆盖。将冻结 Raw 的专用实验与新入口运行结果标清。

## 2. 单槽与安全上传

- [x] 2.1 实现固定单槽 PTS/所有权、按回调实际 key 成对交接及成功后的 key 发布；用重复源 handle、变化帧和首次无包场景核验输入次序和 slot 最大深度。生产编译目标对实验补丁、环境变量、诊断文件无依赖。
- [x] 2.2 对可信布局短时 Map、上传、Unmap 后再作异步提交；以不同 RowPitch、独立 stride、非法 owner/array/锁状态的针对性验证确认错误时不访问越界，未提交输入不占据后端任务。确认异常退出 Unmap/Release 各一次。
- [x] 2.3 用横纵均变化的 Y/U/V、边缘与帧序标记回归 1440p；用 1920×1080 和精确 1918×1078 表面检验 padding、crop 及两平面。Portable 对照记录实际 mix/解码尺寸，主输出请求 1918 时检查 1916 的对齐结果；精确 1918 用独立表面测。对受支持布局比较可见解码内容；对尚未支持的布局验证清晰失败并记录矩阵。
- [x] 2.4 检查 readiness、错误 key、ReleaseSync 故障、设备错误、上一帧已受理后当前源失败的分支。按适用情况用短探针或注入区分是否已取得 key/是否已交包，验证不会覆盖满槽、重复提交或静默继续。真实设备无法安全触发的异常注明覆盖方式。

## 3. OBS 生命周期与候选产物验收

- [x] 3.1 在 Portable 同一候选 DLL 下验证独立 Hybrid MP4、独占四轨回放与录制/回放共享：保存、停止其中一方、最后一方停止并重建。完整解码，核验 PTS/DTS、音轨时长、动态内容，分别记录 slot 尾部与已受理未交付数。
- [x] 3.2 在新进程及同进程重启复核 SAVED→STOPPED→STARTED、请求到首包和首 GOP 跳帧；按同等静置间隔记录私有字节、句柄及进程退出。候选、纯净 x264 及无插件纹理探针 52 轮对照已完成。候选与纹理探针 +15 秒句柄、Event、Thread 增量完全相同，未见候选独有的持续增长；详见[候选资源验收](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/cross-adapter/production-candidate.md#52-轮纹理资源对照结论)。
- [x] 3.3 用完整 Smart Replay Mover 和隔离的源/目标文件夹验证一次代表性保存、移动、缓存重启和再次保存；记录文件大小、配置、事件与超时/重试。近上限或长时运行若尚未协调，明确其未验证范围。
- [x] 3.4 核对已加载模块的实际文件路径及 SHA-256，固定候选提交、DLL 哈希、OBS/驱动、参数与支持矩阵，更新 README 及实验依据。对照冻结同卡和冻结跨卡，按改动和实际异常决定是否需要协调新的整机比较，记录维护者对日常工作流的验收结论。

生产源码已固定为 `34ed8af`。[最终候选复核](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/cross-adapter/production-candidate.md#最终候选复核)记录加载身份、双卡布局、宿主与完整 Mover 短测。3.2 已完成[52 轮对照及短纹理隔离](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/cross-adapter/production-candidate.md#固定候选的重复启停对照)。两轮候选与空纹理长测句柄增量一致，私有内存分别增加 10.7 / 13.0 MiB，继续观察。3.4 已完成 GT1 同期对照、托盘游戏捕获、1.59 GB 回放移动重启和独立显示器补测。保存时有轻微卡顿，详见[日常实测](https://github.com/YaoG722/obs-qsv-multiadapter/blob/b9aa66e915f5e20513258772e0985bee919ff520/docs/research/cross-adapter/production-candidate.md#日常工作流实测2026-12-13)。2026-12-13 维护者接受当前表现及固定生产基线。保存时的轻微卡顿留作观察，归因未定。

## 归档

维护者已授权合并和归档。研究 PR #5 以 `089639b` 合入，生产 PR #6 同步三份正式规格并保留已验收生产提交 `34ed8af`。
