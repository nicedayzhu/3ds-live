# 3DS 端模块结构

本文件记录 `sysmod/`、`app/` 与共享 codec 在 kernel 风格重构后的职责边界。
目标是让协议解析、网络、音频、统计和 launcher 生命周期不再依赖
`live_stream.c` 的文件级状态。

## Old 3DS：单上屏灰度

后台模块在启动时读取 Luma 的机型标志。老机用两个线程、两个核：core 1 上取屏（capture worker）
和发包（sender），core 0 上编码（encoder），中间用双槽环交接。这样取屏和编码互不排队——这是
rec3ds（`3ds-recorder/sysmod/source/main.c`）验证过的分工：它的转换器在游戏核、Huffman 打包在
系统核，注释写明两级挤在一个核时 3 帧会丢 2 帧。
老机只有一种视频格式：**400×120 半高面板的单分量 JPEG**（每列都取、隔行取样），播放器只把
高度放大回 400×240，水平方向是原生像素，
目标 30 FPS，带宽上限 600000 B/s，无音频、无下屏、无行复用、无补片。没有模式开关，
也没有第二套编码器，因此不存在需要接收端选择的格式。

启动器内置两个 CXI：`3dslive.cxi`（New 3DS，并行编码）和 `3dslive-old.cxi`
（`-DLIVE_SMALL_MEMORY`，老机单 worker）。老机实测 Other 提交配额只余 644 KiB，启动器
在启动前比较当前剩余配额与老机模块的装载页、主栈、72 KiB 堆和 64 KiB SOC 总和，再决定
安装哪一个。老机不申请行复用参考缓冲和可选帧计时环，动态分配继续为 SYSTEM 区保留 4 MiB。

### 取屏与编码

`capture.c` 的取屏线程按 30 Hz 绝对时间表被唤醒，`small_video.c` 把一帧拆成"取"和"编"两段：
取在 core 1，编在 core 0，双槽环保证编码器读的时候取屏线程写另一槽（编码器落后一帧以上时丢弃
最旧的待编帧）。
老机的瓶颈是**每帧工作量**，不是带宽：原生 400×240 的单帧实测要 22–25 ms 取屏加
约 42 ms 编码（DCT 27 ms + 熵编码 15 ms，另有 sender 抢占），只能跑到 12–18 FPS，
而每帧 7.8 KB 的 JPEG 在 30 FPS 下才 235 kB/s，离 600000 的上限很远。所以现在改按
**四分之一分辨率**取屏和编码：

1. `small_capture_gray_top()` 隔行隔列取一个 4 位亮度样本（`fb_bgr8_gray4_quarter()`），
   每帧只读 72 KB，输出 200×120、每列 60 字节（每字节两个样本，较小的一行在低半字节）。
   - BGR8 在已映射 VRAM：`native_direct_frame()` 原地隔行隔列读，约 72 KB。
   - BGR8 在 FCRAM：分组 IPCDMA 拷贝（应用的线性映射，我们读不到它的内存），再按同样的
     隔行隔列取样。
   - **为什么不做 2×2 盒式滤波**：CPU 从已映射 VRAM 只有约 13 MB/s，盒式滤波要读 288 KB/帧，
     仅总线就 22–25 ms；实测 VRAM 段管线 50 ms、18.8 FPS（改 DMA 拷贝同样是 288 KB，没有改善）。
     隔行隔列点采样读 72 KB、约 6 ms，配合播放器 2× 双线性放大已经够用。
   - 其他格式（RGBA8/RGB565/RGB5A1/RGBA4）：整帧读取后 `decimate_gray4()` 原地减半，
     这条回退路径只是兜底，正常游戏不会走到。
2. `live_jpeg_encode_gray4_quarter()` 编码 200×120 单分量 JPEG（375 个 MCU，而不是 1500
   个），每个 MCU 行写一个重启标记。编码器的行列数由参数决定，原生 400×240 入口仍在，
   供离线探针使用。
3. 播放器把 200×120 双线性放大回 400×240 再进入画布、录制和 AI 增强，所以下游仍然只看到
   400×240 的上屏。

每帧写入 pending 队列后唤醒 sender 线程，由 `send_top_frame()` 切成 1168 字节数据片，
再加两条交替的 XOR 校验片，使用 `R28P`/`R28F` 与 **36 字节** split 媒体头发送：末尾那个 `u32` 是下屏时间戳，必须为 0（无下屏）。

| 项目 | 值 |
| --- | --- |
| 单帧有效载荷目标 / 硬上限 | 6144 / 12848 字节 |
| 每帧 IPv4 字节（典型 6 KB） | 约 7000 |
| 30 FPS 时的视频码率 | 约 140–210 kB/s 有效载荷，远低于上限 |
| 带宽上限（`R7ST` word 16） | 600000 B/s |
| 能力帧率位图（word 17） | `1 << 30` |
| JPEG 自动质量上限 | 75（四比特源的块边在 55 时可见） |
| 源像素 | 200×120（播放器放大 2×） |

带宽依据是同一局域网内 PC 从老小三读取 `/devZero` 的 FTP 基线。早先（不同时段）三轮各 20 秒
测得 0.708 / 0.692 / 0.665 MB/s；2026-11-28 在 192.168.0.103 复测三轮各 6 秒为
649,740 / 607,537 / 586,767 B/s，最慢一轮略低于 600000 B/s 的上限。因此 600000 是**上限**，
不是目标。四分之一分辨率把带宽从"接近上限"变成"随手够用"，于是空出来的预算换成了更高的
JPEG 质量（上限 80，而不是 55）：200×120 的图像带宽几乎免费，真正的成本是编码时间。
若实测出现缺片，先把 `bytes_per_second` 降到 500000–550000 再比。启用声音的路径在老机上
已关闭。

### 运行期记录

停流后 `live-stats.txt` 记录：灰度 JPEG 帧数、失败数、字节数与峰值、受限块数、最后的
质量、取屏（VRAM / 非 VRAM）成功与失败次数、平均与最长耗时、超过 33.33 ms 的次数、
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

