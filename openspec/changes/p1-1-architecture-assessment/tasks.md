# Tasks

## 1. 源码与协议交付

- [x] 1.1 记录固定提交与验收 DLL 哈希，逐节比较历史与重编 DLL，核实旧 cache 的 Release flags 与独立 VPL probe 构建模式。
- [x] 1.2 提交源码所有权、异步状态、配置、热路径、扩展边界、测试和构建评估，列出保留、简化、待测与未来事项。
- [x] 1.3 设计 T0–T4 对照、质量标定、即时回放与资源趋势协议，列明归因边界并通过 OpenSpec strict。
- [x] 1.4 增加独立 Windows Release configure/build/test preset，构建优化型 P1 源码并完成单元、双卡硬件矩阵、独立码流解码和 Portable OBS E2E 验证。
- [x] 1.5 针对 B580 CBR+LookAhead fallback 的延迟 Private Bytes 回落观察增加定向 50 轮复测模式，核对有效 LookAheadDepth、句柄及等时静置后的内存平台趋势，并记录结果及推断边界。

## 2. 需要维护者选择范围的真实负载实验

- [ ] 2.1 确认本机 3DMark 版本和可用测试后，用单个短配对 block 预演 Time Spy Graphics Tests 的 T0–T4，核对进程识别、OBS/QSV 实际路径、adapter LUID、PresentMon/ETW 采集干扰和组间噪声。本任务尚未执行，需维护者确认测试条件。
- [ ] 2.2 仅在预演说明测试具有区分度后，按交错配对 blocks 采集五组 run，提交原始记录索引、游戏帧时间尾部与 CPU/GPU/OBS 指标并说明失效样本。
- [ ] 2.3 用相同参考帧配对质量与码率，给出匹配区间；记录真实回放保存、重启、逐轨解码、音画标记与静置资源趋势。
- [ ] 2.4 依据结果给出保留现状或局部改动的建议；每项候选包含预期收益、回归样本、失败回退及独立评审结论。
