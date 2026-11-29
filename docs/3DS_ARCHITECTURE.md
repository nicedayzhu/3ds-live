# 3DS 端模块结构

本文件记录 `sysmod/`、`app/` 与共享 codec 在 kernel 风格重构后的职责边界。
目标是让协议解析、网络、音频、统计和 launcher 生命周期不再依赖
`live_stream.c` 的文件级状态。

## Old 3DS：单上屏灰度

Old 3DS 的采集线程在 core 1 读取上屏，编码线程在 core 0 生成 JPEG，发送线程在 core 1 发包。老机启动器选择内置的 `3dslive-old.cxi`；启动时会检查装载页、主栈、72 KiB 堆及 64 KiB SOC 的总提交量。

### 取屏与编码

1. 采集默认按 15 FPS 调度，接收端协商并选用实验档后按 20 FPS 调度。`small_capture_gray_top()` 把 400×240 个源像素逐个转换为 4 位亮度，每帧 48,000 字节。取屏优先使用整帧 DMA 快照。无法分配快照且 VRAM 正在翻页时，两个核各读取同一上屏的 200 列，各用一个独立 DMA 缓冲。只有两半都在同一次显示周期内完成拷贝才能交给 JPEG 编码。停流会等待两侧 DMA 结束。固定地址与应用内存仍可按组采集。
2. 采集与编码使用两个独立帧槽。编码完成才归还帧槽，两个槽都被占用时跳过新的采集。
3. `live_jpeg_encode_gray4()` 输出原生 400×240 单分量 JPEG，每行 8×8 块写入重启标记。编码器为后续纯色块行保留较少字节，文字集中的区域可以使用腾出的空间。播放器按原生尺寸解码。

| 项目 | 值 |
| --- | --- |
| 视频 | 单上屏、4 位灰度输入、400×240，默认 15 FPS，可选实验档 20 FPS |
| 单帧 JPEG 目标 / 硬上限 | 9,344 / 12,848 字节 |
| 带宽上限（`R7ST` word 16） | 600,000 B/s |
| 能力帧率位图（word 17） | 初始为 `1 << 15`，收到 `R28A(session, 20)` 后再加上 `1 << 20` |
| JPEG 自动质量上限 | Q75 |
| 媒体包 | 普通分片 `R28P` / `R28F`（1168 字节载荷），协商宽分片后用 `R28W` / `R28Y`（1336 字节载荷）。两种格式均用 36 字节包头和两条 XOR 校验条带 |
| 音频与下屏 | 关闭 |

### 老机真机收帧记录

同一台 Old 3DS、同一次 Windows 播放器连接，先后以 15 和 20 FPS 为目标，各取 100 秒。两段都接收 400×240 灰度上屏，使用自动 JPEG 质量、固定带宽上限 600,000 B/s 和 1336 字节宽分片。PC 关闭画质增强与补帧，以完整到达的上屏帧数除以采样秒数计算平均收帧率。

| 目标档位 | 100 秒收齐上屏 | 平均收帧率 | 最长两帧到达间隔 |
| --- | ---: | ---: | ---: |
| 15 FPS（默认） | 1456 帧 | 14.56 FPS | 397.76 ms |
| 20 FPS（实验） | 1470 帧 | 14.70 FPS | 372.23 ms |

两段均无解码错误。实验档在同样时长内多收到 14 帧，两档都出现过超过三分之一秒的收帧间隔。复测其他游戏时，可在 Windows 播放器按 **F12** 查看「上屏收齐 FPS」和最长间隔。[播放器截图](images/old3ds-home.jpg)

### 运行期记录

停流后 `live-stats.txt` 记录：灰度 JPEG 帧数、失败数、字节数与峰值、受限块数、最后的
质量、取屏（VRAM / 非 VRAM）成功与失败次数、平均与最长耗时、超过 66.7 ms 的次数、
每 5 秒窗口的取屏/编码/管线耗时、DCT 块复用与缓存命中、以及前 8192 个序号的 UDP 提交
结果。`python scripts/analyze-top-delivery.py <live-stats.txt> <frames.jsonl>` 可按会话和
序号与电脑端的收帧记录对照。

### 上屏取屏基准（离线）

从 Ready 界面按 START 退出启动器，进入游戏并保持推流关闭。按住 L、轻按一次 SELECT 后
松开，在有持续运动的场景中操作 30 秒。蓝灯表示测试已启动，报告写完后熄灭；再次按
L + SELECT、按 HOME 或合盖会中断本轮。测试线程沿用老机编码线程的核心与优先级，按
30 Hz 采上屏并使用与推流相同的读取代码，结果写入 `/3ds/3ds-live/capture30-*.csv`。
`python scripts/analyze-capture30.py <报告.csv>` 给出取屏成功率、按时完成率、内容变化率
和取屏用时分位数。
## 模块

| 模块 | 职责 | 主机测试 |
| --- | --- | --- |
| `live_config.c` | `live.ini` 默认值、解析、校验 | `test_live_config` |
| `live_control.c` | R16C/R23C/R21C/R17A/R19A/R19N/R3FB 解析与 ops 分发 | `test_live_control` |
| `live_status.c` | R7ST/R9ST 及 R16S/16Q/17T/17S/20S/19S/19T/21S/21T 布局 | `test_live_status` |
| `live_audio_sender.c` | 音频队列、IMA ADPCM、冗余批次、R9A1 发送 | — |
| `live_net.c` | socket、发现、探测、租约、网络诊断 | — |
| `live_net_report.c` | `network-status.txt` 单消费者写入 | `test_live_net_report` |
| `live_stats.c` | `live-stats.txt` 快照格式化 | `test_live_stats` |
| `live_row.h` | 行复用锚点/计划类型 | — |
| `live_r20.c` | R20 增量 + LZ4 字典 | — |
| `live_repair_packet.c` | R19P 32 字节头 | `test_live_repair_packet` |
| `live_repair_tx.c` | repair credit、空闲时隙发送、packet report | — |
| `launcher_module.c` | 模块发现、安装、状态轮询、页面切换 | — |

## 仍位于 `live_stream.c` 的核心

- 线程生命周期与资源分配（`live_start` / `live_stop`）；
- capture 快照、编码路径（single/pair）；
- 发送队列、FEC、repair、pacing；
- row key/candidate 协商与发布；
- 状态机对上述模块的编排。

这些部分共享 pending 队列、repair arena、row anchor 和编码工作区，尚未收敛到
单一 `struct live_stream`。后续若继续拆 `live_encoder` / `live_sender`，应先定义
该状态结构，再把模块改为显式接收指针。

## 风格与检查

```powershell
pwsh -File scripts/check-3ds-style.ps1
```

检查范围：`sysmod/`、`app/`、`codec/`。规则见 `docs/CODING_STYLE.md`。

## 验证

```powershell
# 3DS
pwsh -File scripts/build-handheld.ps1 -Bash F:\Tools\msys64\usr\bin\bash.exe

# 主机协议测试
make -C live/tests/native all
# Windows 下用 scripts/verify-all.ps1 统一构建/运行

# PC
pwsh -File live/qt/build.ps1 -QtSdk .toolchains/qt/6.10.3/msvc2022_64

# Android
cd android
flutter analyze
cd android && ./gradlew testDebugUnitTest
```

2026-11-26 的重构批次结果（`scripts/verify-all.ps1`）：

- 3DS 交叉编译通过；
- kernel style 75 个文件通过；
- native tests 23/23 通过；
- PC 客户端构建通过；
- Android analyze + unit test 通过。

当前 `live_stream.c` 约 2120 行，已完成：

- `control()` / `control_receive()` / `send_status_burst()` 分离；
- `encoder()` / `encoder_bottom_worker()` / `encoder_read_plan()` / `encoder_snapshot_raw()`；
- `encode_pair()` → `pair_requantize()` / `pair_publish()`；
- `sender()` / `sender_prepare()` / `sender_purge_pending()` / `sender_select_key()` / `sender_copy_panels()` / `sender_send_frame()`；
- `live_start()` / `stream_reset()` / `stream_open_resources()`；
- `live_stop()` / `stream_join_threads()` / `stream_close_resources()` / `stream_write_stats()`。

## 最终交付状态

2026-11-26 的最终验证（`scripts/verify-all.ps1`）：

- 3DS 交叉编译通过；
- kernel style 79 个文件通过；
- native tests 23/23 通过；
- PC 客户端构建通过；
- Android analyze + unit test 通过。

文件级拆分结果：

| 文件 | 行数 | 职责 |
| --- | ---: | --- |
| `live_stream.c` | ~640 | 生命周期、配置、公开 API、report flush |
| `live_encoder.c` | 769 | 编码、行复用、R20、发布 |
| `live_sender.c` | 440 | pacing、repair、发送队列、sender 线程 |
| `live_control_loop.c` | 452 | 控制接收、发现分发、状态 burst |
| `live_stream_internal.h` | 164 | `struct live_stream` 与跨文件接口 |

所有流状态（settings/counters/buffers/runtime/row/control/net/audio/r20/
repair/pending）都在 `struct live_stream` 中，`live_stream.c` 只保留一个实例。

剩余工作只有掌机实机回归（用户计划稍后执行），不属于代码拆分阻塞项。

