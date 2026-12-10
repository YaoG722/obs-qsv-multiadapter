# Design

## Context

P1 实验性 HEVC 基线固定于 `14202ec1b6c473fa84cfc244cf6570c33e1eacb3`。源码评估、二进制指纹及实验协议见[研究报告](../../../docs/research/06-p1.1-architecture-assessment.md)。

## Decisions

- 保留 P1 历史 Portable DLL 与 P1 源码 commit 作为功能/二进制对照，同时将使用正常 MSVC Release defaults 编译的未修改 P1 源码 DLL 作为新的优化型软件基线。两者分别记录 SHA-256，任何测试须注明实际加载的产物。
- 五组实验复用相同场景、驱动、HAGS 和采集配置。先量化采集工具与运行间噪声，再比较整机收益。细分 map/copy/sync 的仪表版本单独测量。
- 3DMark Time Spy 只作为经维护者确认后的短时可重复预演负载。先验证游戏进程采样、OBS capture 路径及 GPU 归属，单个配对 block 不能用于宣称性能收益。
- 先用故障注入核对三个异步入口的不同策略，再独立提议最小共享原语。编码器用户契约沿用 P1 三份正式规范，因此采用 skip_specs。
- 评审本方案后由维护者决定实验与实现范围。实际游戏、画质和连续回放测量结果另行提交。
