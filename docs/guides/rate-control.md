# HEVC SDR 录制的质量、码率与回放时长

码率控制模式决定编码器的主要控制目标：码率导向的模式适用于带宽或容量约束，质量导向的模式允许码率随内容复杂度变化。不同 GPU 对同一质量参数的实现可能不同，因此相同的 ICQ 数值并不保证相同的画质或文件大小。

## 码率控制参数

| 模式 | 有效的主要输入 | 录制时的意义 |
|---|---|---|
| CBR | 目标 kbps | 以目标速率及缓冲模型分配比特。复杂场景在同一预算下可能损失细节，短窗口码率仍会波动。 |
| VBR | 目标和最大 kbps | 在目标平均速率及峰值约束下给复杂场景更多比特。短片段的平均码率不代表长期平均码率。 |
| CQP | QPI、QPP、QPB，本插件给三者设置相同 QP | 指定不同帧类型的基础量化参数，文件大小随内容变化。 |
| ICQ | ICQQuality，1–51，1 为最高质量 | 编码器根据画面复杂度调整码率，尽量保持观感一致。数值越小，通常保留更多细节并产生更多数据。API 没有规定各设备对应的码率、PSNR 或逐帧 QP。 |

ICQ 28 和 CQP 28 表达不同请求。Target Usage、LowPower、LookAhead、GOP、B 帧、参考帧和驱动也会影响最终决策、速度与体积。比较时保存请求、Query 结果和 Init 后的 GetVideoParam，特别标记回退后的有效参数。插件只向当前模式传递相应参数。[插件参数构造及协商](../../src/vpl-encoder.cpp) · [Intel 的 ICQQuality 定义](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h#L975-L982) · [Intel 的码率控制模式定义](https://github.com/intel/libvpl/blob/ec718e8ede859f16d29c3cdeba3a3025031bc83d/api/vpl/mfxstructures.h#L1425-L1437)

## 低功耗编码的影响

建议保留“自动”。插件会优先开启低功耗编码。如果显卡或驱动不支持这组设置，插件还可以让驱动选择。手动选择“开启”会跳过这一步。

在 UHD 770 上，开启低功耗编码能提高编码速度。同一 ICQ 下，录制文件也可能变大。如果回放缓存经常先达到容量上限，可以用同一段画面试录，比较文件大小和画质，再调整 ICQ。[早期双卡实验](../research/device-binding.md) · [当前后端的开关对照](encoder-settings.md#low-power-on-uhd-770)

## B580 与 UHD 770 的同源编码对照

在 B580 32.0.101.9261、UHD 770 32.0.101.7095 上，用同一可执行文件向两张卡分别送入相同的 180 帧 NV12 和 PTS，二者的 ICQ 请求、Query、初始化读回均为 28。取 Time Spy 两段图形测试（GT1、GT2）各三秒，GT1 得到 3.769 / 11.464 Mbps 和 40.82 / 44.10 dB，GT2 得到 12.856 / 22.433 Mbps 和 40.98 / 43.45 dB（均按 B580 / UHD 排列）。参考帧来自 UHD 回放的解码，PSNR 只衡量再编码相对这份输入新增的失真。历史官方 B580 与插件 B580 的两段码率差均小于 1%。这些控制支持目标适配器及运行时是这两组码率差异的主要来源，不能从中拆分硅片、固件和驱动各自的贡献。[同源复算方法](../../experiments/cross-adapter/README.md#identical-input-comparison)

两卡均读回 TU4、LowPower On、异步深度 4、GOP 120、参考距离 3。同卡对照取 GT1 和 GT2 各自第 15–55 秒，官方与插件分别为 3.387 / 3.366 和 8.414 / 8.474 Mbps。早期用压缩流和原始帧混合计算的 PSNR 受时间基准影响。上文采用解码后逐帧对齐的 NV12 结果，码率不受这次修正影响。

rigaya 的 HEVC 8-bit normal 两组独立样本给出了相似方向。下表按十进制 Mbps 转换原日志中的 kbps，质量取日志 VMAF。[测试脚本](https://github.com/rigaya/vq_results/blob/ade793e6f23e62a007a412f226720e3d43bdb430/scripts/ssim.py) · [素材 1 B580](https://github.com/rigaya/vq_results/blob/ade793e6f23e62a007a412f226720e3d43bdb430/results/ssim1_log_RIGAYA10-PC_b580.txt) · [素材 1 UHD](https://github.com/rigaya/vq_results/blob/ade793e6f23e62a007a412f226720e3d43bdb430/results/ssim1_log_RIGAYA2-PC_i9_12900k.txt) · [素材 2 B580](https://github.com/rigaya/vq_results/blob/ade793e6f23e62a007a412f226720e3d43bdb430/results/ssim2_log_RIGAYA10-PC_b580.txt) · [素材 2 UHD](https://github.com/rigaya/vq_results/blob/ade793e6f23e62a007a412f226720e3d43bdb430/results/ssim2_log_RIGAYA2-PC_i9_12900k.txt)

| 设备与 ICQ | 素材 1 Mbps | 素材 1 VMAF | 素材 2 Mbps | 素材 2 VMAF |
|---|---:|---:|---:|---:|
| B580 28 | 2.039 | 94.96 | 0.950 | 88.71 |
| UHD 770 28 | 3.140 | 97.10 | 2.057 | 92.87 |
| UHD 770 32 | 1.921 | 94.24 | 0.997 | 88.55 |

在这两段素材上，UHD 32 接近 B580 28。用实际录制中的运动、纹理、暗部和界面场景，比较多个 ICQ 值，才容易找到适合自己内容的设置。插件按用户选定的数值请求 ICQ。

| 比较目标 | 实验方法 |
|---|---|
| 相同用户配置下的设备差异 | 保持用户配置一致，记录两卡有效参数、游戏帧时间、OBS 跳帧、质量和文件大小。此时目标硬件与交付路径同时改变。 |
| 相近画质下的码率与性能 | 各卡编码同一参考帧序列，核对帧序、色域/范围、裁剪、GOP、编码耗时。选多组 ICQ，在多段素材上比较相近 VMAF/PSNR 的工作点，回看运动细节和伪影，再测实际负载。 |
| 帧交付机制的独立影响 | 固定源、目标 GPU、驱动、输入、PTS 和有效编码参数，只换传输。用动态 Y/U/V 验证内容、顺序和重复帧，再按相同区间比较同步等待、回调占用及输出。 |

正式版本的 Time Spy 对照在相同用户设置下再次观察到不同 GPU 的码率差异：UHD 770 在 GT1、GT2 片段中的视频码率分别约为插件 B580 的 2.94 倍、1.81 倍。该实验比较端到端性能，不匹配输出画质，亦不替代上述同源实验。完整数据见 [v0.1.0 性能基线](../research/benchmark-v0.1.0.zh-CN.md)。

## 回放缓存容量与时长

OBS 33.0.3 高级输出在 ICQ/CQP 下将配置的时间和容量同时交给回放缓冲；其 CBR/VBR 分支传给回放输出的大小限制为零。回放 mux 按压缩包大小和 DTS 管理队列，并按关键帧成组清理。9999 MiB 是包数据预算，进程工作集和最终 MP4 字节数另有开销。[高级输出设置](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/frontend/utility/AdvancedOutput.cpp) · [回放队列](https://github.com/obsproject/obs-studio/blob/f2aa9ce69caa7239ef26660b5889de4f53d9880e/plugins/obs-ffmpeg/obs-ffmpeg-mux.c#L973-L1045)

以 18000 秒和 9999 MiB 为例，按 9999 × 2²⁰ × 8 / 18000 计算，要覆盖五小时，视频和全部音轨的平均总码率预算约为 **4.66 Mbps**。四轨若分别按 160、256、160、160 kbps 估算，视频约余 **3.92 Mbps**。总平均 20 Mbps 时，容量约够 **69.9 分钟**。实际保留长度取决于近期内容、各轨实测包大小、时间上限及关键帧边界。用代表性回放的全部流计算平均码率，能比用几秒图形测试窗口更好地估计日常缓存时长。
