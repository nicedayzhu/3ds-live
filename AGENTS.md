# AGENTS.md

面向在本仓库中修改代码的 AI 代理与开发者。先读这一页，再按需打开 `docs/` 的专题文档。

- 最后更新：2026-11-28。Old 3DS 已收敛为「上屏 200×120 采样、播放器放大回 400×240 的灰度 JPEG、
  30 FPS、600000 B/s」一种格式。
- 项目版本：见根目录 `VERSION`（当前 `0.1.13`）。
- 维护者：nicedayzhu，MIT 许可。

## 0. 一句话

3DS Live 把 Nintendo 3DS 系列掌机的上下屏（可选游戏立体声）经 Wi-Fi 用 UDP 投到 Windows 播放器或
Android 手机。掌机端 = 启动器（3DSX/CIA）+ 后台系统模块（CXI）；PC 端是可选的 AI 画质增强播放器。

## 1. 组件与仓库地图

| 路径 | 技术栈 | 职责 | 产物（均在 `.gitignore` 内，勿提交） |
| --- | --- | --- | --- |
| `app/` | devkitARM + libctru | 启动器：从 RomFS 校验/安装内置系统模块，显示设备、连接与安装状态 | `app/3ds-live.3dsx`、`app/3ds-live.elf`、`app/3ds-live.smdh`、`app/build/3ds-live.cia` |
| `sysmod/` | devkitARM + libctru | 后台系统模块：热键、双屏 DMA 采集、JPEG 编码、FEC/补片、UDP 收发、DSP 音频 | `sysmod/3dslive.cxi`、`sysmod/3dslive-timing.cxi`、`sysmod/build/` |
| `codec/` | 可移植 C11 | 协议报文、JPEG 行复用/压缩、分片、纠错、码率与节奏、发现报文。**同时编入 CXI 与主机测试** | — |
| `live/qt/` | C++ / Qt 6 Widgets | Windows 播放器：接收、解码、AI 增强（FBCNN/SPAN/RIFE）、录制 MP4、RTSP 输出、诊断 | `live/build/native-cmake/`、`dist/Windows/` |
| `live/tests/native/` | C11 + host gcc | 26 个主机测试，覆盖报文格式、预算、发现租约、配置解析、四分之一取屏等 | `live/build/native-tests/` |
| `live/config/live.ini.example` | — | SD 卡配置模板，随包分发到 `SD/3ds/3ds-live/` | — |
| `android/` | Flutter + Kotlin | Android 接收端。Dart 负责 UI/状态，Kotlin 前台服务负责发现、FEC、行复用、LZ4、ADPCM | `android/build/`、`android/android/build/` |
| `scripts/` | PowerShell 7 | 构建、风格检查、版本、打包、一键验证 | — |
| `docs/`、`live/docs/` | Markdown | 使用指南、架构、协议、CI、发布、真机测量报告 | — |
| `third_party/` | 上游源码 | `JPEGENC`（JPEG 编码）、`lz4`（下屏压缩）、`PCEnhance`/`SPAN`（PC 模型与许可） | — |

协议有两个层次：`docs/PROTOCOL.md` 是标签速查表，`live/docs/PROTOCOL.md` 是逐字段的权威说明。

## 2. 构建与验证

### 2.1 本机（开发机）已验证的工具链

| 组件 | 路径 | 版本 |
| --- | --- | --- |
| devkitPro（devkitARM + libctru + makerom/bannertool/3dsxtool） | `D:\Games\Old_Times\3ds\toolchain\sdk\opt\devkitpro` | gcc 16.1.0 |
| MSYS2（bash + make + host gcc） | `F:\Tools\msys64`（`usr\bin\bash.exe`、`usr\bin\gcc.exe`、`mingw64\bin\mingw32-make.exe`） | make 4.4.1 |
| Qt MSVC x64 | `.toolchains\qt\6.10.3\msvc2022_64` | 6.10.3 |
| Visual Studio（MSVC + CMake + clang-format） | `C:\Program Files\Microsoft Visual Studio\18\Community` | MSVC 14.44，clang-format 20.1.8 |
| Flutter | `D:\Games\Old_Times\3ds\cia-bridge\.toolchains\flutter-sdk\flutter` | 3.47.9 |
| JDK 17（Gradle 用；`JAVA_HOME` 当前指向 JDK 8，需覆盖） | `F:\work\music_online_apk\.toolchains\jdk17` | 17.0.20 |
| Android SDK | `F:\work\music_online_apk\.toolchains\android-sdk` | android-35/36 |
| Python | `C:\Python314`（`app/make_launcher_logo.py` 与打包脚本需要 Pillow） | 3.14 |

devkitPro 包里**没有** `make` 和 POSIX shell，所以掌机构建必须借 MSYS2 的 bash；`scripts/build-handheld.ps1`
会把 `DEVKITPRO`/`DEVKITARM`/`PATH` 在 bash 里拼好。`scripts/verify-all.ps1` 的默认参数已经指向上述路径。

### 2.2 命令

```powershell
# 掌机：启动器 + 后台模块 + 打包到 dist/SD
.\scripts\build-handheld.ps1 -Bash 'F:\Tools\msys64\usr\bin\bash.exe'
make handheld                      # 等价的 make 入口，需已在 devkitPro 环境内

# 只重建后台模块（迭代 sysmod/ 时最快）
make -C sysmod LIVE_FRAME_TIMING=0

# 主机测试（26 个）
make test                          # 等价 make -C live/tests/native check

# 3DS C 代码风格（kernel style，clang-format 逐文件 --dry-run --Werror）
pwsh -File scripts/check-3ds-style.ps1

# Windows 播放器（-SkipTests 可跳过 ctest，-TensorRT 需本机 CUDA/TensorRT）
.\live\qt\build.ps1 -QtSdk .toolchains\qt\6.10.3\msvc2022_64 -Models D:\Models\3ds-live

# Android
cd android; flutter analyze
cd android; .\gradlew.bat testDebugUnitTest

# 一键跑完上面全部（3DS + 风格 + 主机测试 + PC 构建 + Android）
.\scripts\verify-all.ps1 -Bash 'F:\Tools\msys64\usr\bin\bash.exe'

# 发布打包（需要先有 dist/Windows 与掌机产物）
.\scripts\package.ps1
```

产物位置：

- 掌机：`dist/3ds-live.3dsx`、`dist/3ds-live.cia`、`dist/SD/3ds/3ds-live/`、`dist/SD/luma/sysmodules/0004013000F1D402.cxi`。
- PC：`dist/Windows/3DS-Live.exe`（+ `dist/Windows/runtime/`）；CMake 缓存在 `live/build/native-cmake`，
  测试可执行文件在其 `Release/` 下，可用 `ctest --test-dir live/build/native-cmake -C Release` 运行。
- 发布 ZIP：`dist/3DS-Live-<version>-Windows-x64-New3DS.zip` 与 `.sha256`；`package.ps1` 会回读校验
  ZIP、CXI title ID、CIA/3DSX 内嵌 CXI、`files.sha256` 等，任何一项不匹配都会失败。

### 2.3 最近一次验证结果（2026-11-28，当前工作树）

- `scripts/check-3ds-style.ps1`：94 个文件通过（`capture.c`、`small_video.c`、`live_jpeg.c` 等已格式化）。
- `make test`：26/26 主机测试通过（新增 `test_gray_quarter`：四分之一取屏与 200×120 编码）。
- 3DS 交叉编译：`3dslive.cxi`、`3dslive-old.cxi`、`3ds-live.3dsx`、`3ds-live.cia` 均由当前源码构建，
  两个模块变体都无警告。
- PC：`cmake --build live\build\native-cmake --config Release` 通过；按 §2.4 准备环境后 `ctest` 26/26 通过。
- Android 本轮未验证。

### 2.4 在 PowerShell 里手动跑 PC 测试

直接 `ctest` 会因为缺 DLL、缺 `TEMP`、缺模型路径而失败。按 `live/qt/build.ps1` 的做法准备：

```powershell
$qt = (Resolve-Path '.toolchains\qt\6.10.3\msvc2022_64').Path
$runtime = (Resolve-Path 'dist\Windows\runtime').Path
$build = (Resolve-Path 'live\build\native-cmake').Path
Copy-Item "$runtime\onnxruntime.dll","$runtime\DirectML.dll" "$build\Release" -Force
$env:PATH = "$runtime;$qt\bin;$build\Release;$env:PATH"
$env:QT_PLUGIN_PATH = "$qt\plugins"
$env:QT_QPA_PLATFORM = 'offscreen'
# 缺这一项时 offscreen 找不到字体，控件宽度变化会让 viewer 用例误报失败。
$env:QT_QPA_FONTDIR = Join-Path $env:SystemRoot 'Fonts'
$env:TEMP = $env:TMP = "$build\test-temp"; New-Item -ItemType Directory -Force $env:TEMP | Out-Null
```

另外 `MSBuild` 会因为 Windows 环境同时存在 `NO_PROXY` 和 `no_proxy` 报
`MSB6001 ... 已添加项`；先 `Remove-Item Env:NO_PROXY,Env:no_proxy,...` 再构建。

## 3. 3DS 端架构

### 3.1 进程与线程

两个独立进程：

- **启动器 `app/`**：普通应用（3DSX/CIA）。`app/source/main.c` 初始化 gfx → `launcher_module_start()`
  （`romfsInit` → `module_install("romfs:/3ds-live.cxi", "sdmc:/")` 按内容更新 SD 上的模块 → 若有模块
  进程在跑，比对 build ID 得到 `CURRENT_BUILD`/`OLD_IDLE`/`OLD_BUSY` → 等待状态或提示重启）→ 主循环
  轮询 `sdmc:/3ds/3ds-live/status.txt` 与设备信息 → 绘制。START 退出，X 切换中英文。
- **系统模块 `sysmod/`**：Luma3DS 外部 sysmodule，title ID `0004013000F1D402`，无 APT 前台会话，
  自己初始化堆（384 KiB）、SRV、FS/SD、PTM。入口 `sysmod/source/main.c`。

`sysmod` 的线程（栈、优先级、核心）：

| 线程 | 位置 | 优先级 / 核心 | 说明 |
| --- | --- | --- | --- |
| 主循环 | `main.c` | 主线程 / core 0 | 通知、热键 `R+SELECT`（读 `0x1EC46000`）、`capture_poll()`、状态发布 |
| converter（New） | `capture.c` `convert_main` | `0x30`/core 2（失败回退 `0x3f`/core 1） | DMA 完成后做 YCbCr 转换并 `live_submit()` |
| capture（Old） | `capture.c` `small_capture_main` | `0x3f` / core 1 | 30 Hz 唤醒 → `small_video_frame()`：取屏写进双槽环，交给编码线程 |
| gray encoder（Old） | `small_video.c` `gray_encoder_main` | `0x30` / core 0 | 从双槽环取帧 → 200×120 灰度 JPEG → pending 队列 + 唤醒 sender |
| encoder[0]（New） | `live_stream.c` | `0x3e` / core 2 | 上屏编码 |
| encoder[1]（New） | `live_stream.c` | `0x3e` / core 3 | 下屏 worker，靠 `events[1]`/`events[2]` 同步 |
| sender | `live_stream.c` | `0x3e` / core 1，16 KiB 栈 | 发送队列、FEC、补片、pacing；**同时**驱动 `control()`（收包/发现/状态 burst）与 `send_audio()` |
| status worker | `main.c` | `0x3f` / core 1 | 写 `status.txt`、控制通知灯（PTM） |
| audio | `capture.c` `audio_main` | `0x18` / core 1 | 仅当 `live_audio_active()` 时创建；老机永远不创建 |

### 3.2 数据通路

```
LCD 帧缓冲 (VRAM/FCRAM) --svcStartDmaCopy--> capture.c poll_screen
      --> converter 线程: live_jpeg_source_update（只转换变化的 MCU）--> live_submit
      --> encoder 线程: encoder_snapshot_raw -> encode_job(live_jpeg_render)
                        -> pair_requantize / measure_pair（行复用、R20 LZ4）
                        -> pair_publish（写 pending 队列）
      --> sender 线程: sender_prepare -> sender_send_frame（R10P/R10F 或 R3P2/R3F2，补片 R19P）
DSP 混音 --audio_main--> live_audio_submit -> send_audio（IMA ADPCM，R9A1）
```

关键点：

- `struct live_stream`（`sysmod/source/live_stream_internal.h`）是唯一的流状态容器，`live_stream.c` 只保留
  一个实例；编码器/发送器/控制循环都通过它共享状态，读写共享字段必须持 `stream.runtime.lock`。
- 屏幕掩码（`settings.screen_mask`，1=上屏 2=下屏 3=双屏）是协商状态：`apply_screen_mask_locked()`
  会清空 pending 队列、清 repair 历史、丢弃行复用参考，并 `++config_epoch`。凡是拿到 epoch/mask 快照的
  地方（`encode_single_screen`、`pair_publish`、`encoder_read_plan`）都要复查，避免用旧掩码发帧。
- 行复用（`R17K`）、补片（`R19N/R19P`）、下屏 LZ4（`R20S/R20D`）都是可选能力，需要接收端显式确认；
  它们依赖 `stream.row.banks`，Old 3DS 上不分配。
- 运行期落盘：`sdmc:/3ds/3ds-live/status.txt`（模块状态，含 `model=`）、`live-stats.txt`（停流统计）、
  `network-status.txt`（网络诊断）。改字段名会影响启动器与用户排障习惯。

上面的流程是 New 3DS 的；老机走 `small_capture_main` + `small_video_frame()`，不经过
`poll_screen`/`live_submit`/`pair_publish`，细节见 §4.2。

### 3.3 协议约束（改动前必读）

- 所有报文 = 4 字节 ASCII magic + little-endian `u32` 序列。标签语义见 `docs/PROTOCOL.md`。
- **标签只在 `codec/include/live_wire.h` 里写一次**：`LIVE_TAG_*` 常量按"接收端→掌机 / 掌机→接收端 /
  媒体 / 旧格式 / 发现"分组，命名说明用途（`_OFFER` 宣告能力、`_ACK` 应答、`_REPORT` 诊断、`_DATA`/
  `_PARITY` 媒体与校验条）。业务代码一律用常量，禁止再写 `"R23C"` 这样的字面量；比较用
  `live_wire_has_tag()`，写入用 `live_wire_put_tag()`。新增格式先加常量，再补
  `live/tests/native/test_live_wire.c` 的字节断言与 `docs/PROTOCOL.md`。
- Android 端由 `android/android/app/src/main/kotlin/.../stream/Tags.kt` 逐条镜像同一个头文件（同样按方向
  分组、同名后缀），`TagsTest` 与 `test_live_wire.c` 用字面量各钉一遍。加标签时**三处一起改**：
  `live_wire.h`、`Tags.kt`、两个测试。
- 测试代码是**故意**保留字面量的：`test_live_wire.c`、`live/qt/test_session.cpp`、`test_transport.cpp`
  里的 `"R28P"` 就是协议本身，改动 `live_wire.h` 会在测试里先失败，而不是等到真机联调才暴露。
- 状态：`R7ST`（76 字节，无音频）/ `R9ST`（108 字节，带音频），每秒一次。报文偏移 68 处的 `u32` 是
  **最大支持码率**，偏移 72 处是**支持的 FPS 位图**（零基 word 16/17，`live_fps.h` 的
  `live_fps_flag()`）。接收端对这两个字段做校验，`capability` 必须在
  `LIVE_MIN_RATE`(400000)–`LIVE_MAX_RATE`(2000000) 之间。
- 配置：`R6CF`（20B）→ `R10C`（24B，带 combined FEC）→ `R16C`（28B，带 JPEG Q）→ **`R16C` v2（32B，
  末尾追加屏掩码）**；`R17A` 确认行复用；`R23C` 只改屏掩码；`R19A` 宣告补片；`R3FB` 回传接收统计。
- 媒体：`R10P`/`R10F`（双屏组合，4 条 FEC）、`R3P2`/`R3F2`（单屏，每屏 2 条）、`R19P` 定向补片。
- **不要改字段顺序、长度或字节序**。这些标签同时被 `live/qt/receiver.cpp`（状态长度判定在
  `receiver.cpp:554`）和 Android 的 `android/android/app/src/main/kotlin/.../stream/{Tags,Wire}.kt` 解析。
  改协议要三端同步，并补 `live/tests/native/` 与 `live/qt/test_session.cpp` 的用例。

## 4. Old 3DS：单上屏灰度

老机只有**一种**视频格式，没有模式开关：上屏按 400×120 采样（每列都取、隔行取一个 4 位亮度
样本）、单分量灰度 JPEG、播放器只把高度放大回 400×240、目标 30 FPS、带宽上限 600000 B/s、
无音频、无下屏、无行复用、无补片。之所以不是原生 400×240：一帧 288 KB，而 VRAM 桥只有约
14 MB/s，读一次要 20 ms、跨过了 16.7 ms 的显示场（实测 41% 的取帧跨换页 → 画面水波状撕裂），
且编码要 23 ms。半高面板读 144 KB、约 10 ms，落在同一个场里，编码也降到约 11 ms。设计说明见
`docs/3DS_ARCHITECTURE.md` 的「Old 3DS：单上屏灰度」一节，报文见
`live/docs/PROTOCOL.md` 的「Old 3DS native grayscale JPEG (R28)」。

### 4.1 机型判定与模块选择

`sysmod/source/main.c` 在 `main()` 开头调用 `svcGetSystemInfo(&newModel, 0x10000, 0x201)`，
失败回退 `osGetApplicationMemType() < 6`，结果存 `static bool oldModel`。

`sysmod` 因此编译两份：

| 模块 | 编译参数 | 用途 |
| --- | --- | --- |
| `sysmod/3dslive.cxi` | 默认 | New 3DS，两个编码线程（core 2/3）+ converter |
| `sysmod/3dslive-old.cxi` | `OLD3DS=1` → `-DLIVE_SMALL_MEMORY` | Old 3DS，取屏 worker（core 1）+ 编码 worker（core 0），16 KiB JPEG 缓冲、72 KiB 堆、64 KiB SOC |

启动器把两个 CXI 都打进 RomFS，启动前比较主机剩余 Other 配额（老机实测只有 644 KiB）与
`app/module_image_pages.py` 从 NCXO exheader 读出的装载页 + 主栈 + 堆 + SOC 总和，选择要安装的
一份。`LIVE_SMALL_MEMORY` 是两边的分水岭：改 `sysmod` 时**务必两个变体都编译**。

### 4.2 数据通路

```
上屏 (BGR8，VRAM 或 FCRAM)
  → small_capture_gray_top()                          （唯一入口：400×120、每列 60 字节）
       ├ 已映射 VRAM：native_direct_frame() 原地分列读取（64 位加载先取整列）
       └ FCRAM：native_dma_frame() 分组 IPCDMA 后在缓存里取样
     两者都走 fb_to_gray4_half()，读之前先 align_to_flip() 等一次换页。
  → 双槽环（core 0 的编码线程）
  → live_jpeg_encode_gray4_half()                     （750 个 MCU，400×120 单分量 JPEG）
  → pending 队列（单面板，length[1] = 0）
  → send_top_frame(): R28P ×N + R28F ×2（1168 字节片、两条交替 XOR 校验）
```

要点：

- 老机的取屏与编码分在**两个核**上：capture worker（core 1）只负责把 200×120 帧取进双槽环，
  `gray_encoder_main`（core 0，`small_video_encoder_start/stop()` 随 capture 启停）负责 JPEG 与入队。
  这是抄 rec3ds 的两级流水（它的 converter 在游戏核、Huffman 打包在系统核）：两级挤在 core 1 时
  编码永远排在取屏和发包后面，30 FPS 没有余量。`live_stream.c` 只创建 sender 线程（它同时驱动
  `control()` 与 `send_audio()`）。
- `settings.old_model` 只在 `LIVE_SMALL_MEMORY` 构建里会被置真；`live_requested()` 强制
  `fps = LIVE_OLD_FPS`、`rate = min(cfg.rate, LIVE_OLD_MAX_RATE)`、`audio = false`、
  `compact_jpeg = false`、`screen_mask = 1`。
- `apply_screen_mask_locked()` 在老机上直接返回：接收端的 `R23C {mask=3}` 不会把老机拉回双屏。
- JPEG 编码器要求输出缓冲容量 ≥ `LIVE_GRAY_JPEG_MAX_BYTES`(12848)，画质围绕目标
  `LIVE_GRAY_JPEG_TARGET_BYTES`(9344) 自适应；质量自动上限 `LIVE_GRAY_QUALITY_MAX`(75)。
  半高面板（400×120）把时间和带宽都省下一大半，于是质量从 55 提到 75：四比特源只有 16 级，
  高画质买到的是"不再叠加第二重量化"，平坦区域不再出现块边。
- 编码器的行列数是参数：`encode_gray4(..., rows, columns)`，打包列宽 `4 * rows` 字节；
  原生 400×240 入口（`live_jpeg_encode_gray4`、`live_jpeg_encode_gray4_bands`）保留给离线探针，
  打包布局不变（每列 `4 * rows` 字节、低半字节是较小的一行）。
- 单帧典型 4–6 KB（播放器默认「省流」档是 Q20，约 3.7 KB、115 kB/s），30 FPS 下远低于 600000 上限。
- **取样的字节数就是老机的命门**：CPU 从已映射 VRAM 只有约 13 MB/s（FCRAM 快 3–4 倍）。2×2 盒式
  滤波要读 288 KB/帧，仅总线就 22–25 ms，VRAM 段实测管线 50 ms / 18.8 FPS（改成 DMA 拷贝也一样，
  因为它同样要搬 288 KB）；隔行隔列点采样只读 72 KB，约 6 ms。FCRAM 帧缓冲读不到我们的进程里
  （属于应用映射），所以仍然走 DMA，但 DMA 之后也只取样四分之一的像素。
  历史数据见 `live/build/old3ds-run-20261128/`，不要"优化"回 2×2 或整帧转换。

### 4.3 关键常量与状态

| 位置 | 含义 |
| --- | --- |
| `sysmod/source/live_config.h` | `LIVE_OLD_FPS 30`、`LIVE_OLD_MAX_RATE 600000`、`live_limit_old_model()` |
| `codec/include/live_jpeg.h` | `LIVE_GRAY_HALF_BYTES`(24000)、`LIVE_GRAY_JPEG_TARGET_BYTES`(9344)、`LIVE_GRAY_JPEG_MAX_BYTES`(12848)、`LIVE_GRAY_QUALITY_MAX`(75) |
| `codec/include/convert.h` | `fb_bgr8_gray4_quarter()`：每列 60 字节的隔行隔列取样 |
| `R7ST` word 16 / 17 | 600000 / `1 << 30` |
| `sdmc:/3ds/3ds-live/status.txt` | `model=Old3DS|New3DS` |
| `live-stats.txt`、`live-stats-gray.txt` | 灰度帧数/字节/峰值、取屏耗时、每 5 秒窗口、提交序号 |

带宽是上限而非目标：400×120 的 JPEG 约 6 KB/帧，30 FPS 约 180 kB/s 有效载荷。2026-11-28
从 192.168.0.103 实测 FTP `/devZero` 三轮为 649,740 / 607,537 / 586,767 B/s，最慢一轮略低于
600000 上限；如果真机测试看到缺片，先把 `bytes_per_second` 降到 500000–550000 再比。

### 4.4 PC 端对应的行为

- 收到 `R28P` 判定为单上屏流，`Pipeline::setTopOnly(true)`；`compose(..., singleTop)` 输出
  **400×240** 画布而不是 400×480 带黑下屏。
- `transport.cpp` 的 `nativeGrayJpeg()` 接受 400×240、400×120（当前固件）和 200×120（旧固件），
  都要求单分量；`imaging.cpp` 对 400×120 只把高度放大到 400×240（水平是原生像素），对 200×120
  才两个方向都放大，之后画布、录制、AI 增强仍然只看到 400×240。
- 播放器窗口、`Timeline` 的旧面板补丁、MP4/RTSP 输出都按画布尺寸判断「单屏 / 双屏」，
  改动这些地方时保持 `height == 480 * scale` / `240 * scale` 的判定一致。
- `receiver.cpp` 的 `top_only` 字段会出现在 stats JSON 里，client 据此调整窗口。
- `R7ST`（76 字节）表示无音频：`timeline.setAudioEnabled()` 现在按状态长度更新，
  不会再为老机拉静音。
- 自适应码率在设备上限 ≤1 MB/s 时可以降档到 500000/400000（旧逻辑的 700000 地板会卡死）。
- 录制/RTSP 的帧率使用协商后的 `effective_fps`，画布尺寸按单屏/双屏选择。

### 4.5 已删除的实验路径

以下内容曾经存在、现已从 3DS 端移除，不要再加回来：`old3ds_mode=top|dual|gray` 配置项、
`old_cache` / `old_capture_priority` / `old_reader` 诊断开关、`small_gray_vram_*` 分段 VRAM 读取
（实测 63 ms/帧，比整帧读取的 37 ms 更慢）、LTC1 图块（`R15P`/`LTC1`）、LTCZ（`R25S/R25A`）、
200×120 灰度图块（`R26`/`LTG1`）、原生灰度图块（`R27`/`LTG2`）、250×150 灰度（`R31`/`LG4D`、
`R32`/`LG6Q`）、采样彩色 JPEG（`R24A`）、老机双屏 15 FPS 模式。

`codec/` 里仍保留少数不再被调用的实现（`live_encode_gray_top/native`、`live_decode_gray_top`、
`live_encode_top_tiles`、`live_jpeg_encode_sampled` 及 `live_gray*.h` / `live_tile_wire.h`），
它们由 `-ffunction-sections --gc-sections` 丢弃，不影响镜像大小；如需清理连同
`live/tests/native/test_live.c`、`test_sampled_jpeg.c` 一起删。

PC 端仍保留这些旧格式的解码器与 `receiver_top_tiles` 用例，作为向后兼容，不影响新固件。

### 4.6 上真机前应验证

1. `status.txt` 出现 `model=Old3DS`，且安装的是 `3dslive-old.cxi`（否则配额不足会启动失败）。
2. 播放器底栏显示 30 FPS / 0.60 MB/s，画面是 400×240 单屏，无黑下屏。
3. 持续运动场景按 F12 观察一分钟：上屏收齐 FPS、源呈现 FPS、最长间隔。
4. 停流后看 `live-stats.txt`：`gray_capture_flipped_frames` 应接近 0（撕裂消失的硬指标）、
   取屏成功/失败、`gray_jpeg_mean_bytes`（应约 3–7 KB）、每 5 秒窗口 `pipeline_mean_us`
   是否稳定低于 33.33 ms；`screen0_convert_mean_us` 应从约 22 ms 降到约 5 ms。
5. 扩展内存标题可能让掌机启动时重启，属于已知限制。

## 5. 代码规范与提交

3DS 端（`sysmod/`、`app/`、`codec/`）用 Linux kernel driver 风格，细则见 `docs/CODING_STYLE.md`：

- 8 字符 tab 缩进，续行用 tab + 空格对齐，每行 ≤ 80 列，禁止一行多语句。
- K&R 大括号；指针星号靠变量名（`struct screen *screen`）；注释只用 `/* */`，只解释「为什么」。
- 小写下划线命名；不用 `typedef` 隐藏结构体，类型写 `struct live_stream`。
- 文件内状态一律 `static`；跨文件接口放头文件并加 `live_` 前缀；全局可变状态集中到一个 `struct`，
  通过指针传递，禁止散落的 `static u32 foo, bar;`。
- 布尔用 `bool`/`true`/`false`；共享字段要么统一持锁，要么统一 `__atomic_*`，不要混用；
  加锁的函数用 `/* Called with ... held. */` 标注。
- 单函数尽量 ≤ 40–50 行；参数超过 5 个改传结构体指针；早返回处理错误。

`codec/` 必须保持可移植：不得引入 `<3ds.h>` 或 POSIX 网络头（如 `<arpa/inet.h>`），因为它同时被
`make test` 用主机 gcc `-Wall -Wextra -Werror` 编译。

提交信息用英文 `type(scope): summary`，scope 取 `3ds`、`pc`、`3ds-pc`（或 `docs`、`build`、`ci`、
`release`），例如 `fix(pc): restore video when an AI model fails`。一个提交只做一类改动；行为变更与
格式变更分开提交。**不要为了让格式检查通过而改变协议字节、时序或线程模型。**

版本与发布：`scripts/bump-version.ps1 <x.y.z>` 会同步 `VERSION`、`android/pubspec.yaml`、
`android/lib/version.dart`；CIA 的 title version 由 `app/cia_version.py` 从 `VERSION` 推导
（`((major+2)<<10)|(minor<<4)|micro`），用于让旧测试版能直接升级，正常发版不需要手改。

## 6. 陷阱与注意事项

- **构建产物不是源码**。`dist/`、`**/build/`、`*.3dsx`、`*.cia`、`*.cxi`、`*.elf`、`*.smdh`、
  `live/qt/models/`、`.toolchains/` 全部被忽略。`app/3ds-live.3dsx`、`sysmod/3dslive.cxi` 就在源码目录
  里，但它们每次构建都会被覆盖。
- **`live/build/` 是个垃圾场**（两万多文件）：里面有历史实验、上游 SPAN/BasicSR 源码副本、Python 虚拟
  环境、真机报告。全文搜索时请排除它，否则大部分命中都是噪音。真正的源码只在 `sysmod/`、`app/`、
  `codec/`、`live/qt/`、`live/tests/`、`android/lib`、`android/android/app/src`。
- **单上屏媒体头必须是 36 字节**：`R28P`/`R28F`（以及 R15/R26/R27/R31/R32）在 32 字节标准头之后
  还有一个 `u32` 下屏时间戳，**必须为 0**；`live/qt/transport.cpp` 用它判断"下屏缺席"，非零会直接
  丢掉整包（表现是两端都显示已连接、但没有画面）。常量见 `live_pair.h` 的
  `LIVE_MEDIA_HEADER`/`LIVE_SPLIT_HEADER`。PC 测试用自己拼的 36 字节头，所以"测试全绿"并不能证明
  固件发的包能被接受——改协议后要么真机联调，要么给发送端加一个能跑在主机上的打包函数。
- **协议改动要三端同步**（CXI、`live/qt`、Android `Tags.kt`），并注意 `receiver.cpp` 用的是**报文长度**
  判定版本（68/76/108），加字段会直接让旧判定失效。
- **CIA 内嵌 CXI**：`app/Makefile` 把本次构建的 CXI 打进 3DSX/CIA 的 RomFS，启动器按 build ID
  （`sysmod/Makefile` 的 sha256 摘要）判断是否需要更新。只改 `sysmod/` 也要重新跑 `make handheld`，
  否则装到掌机上的还是旧模块。
- **`dist/SD/luma/sysmodules/0004013000F1D402.cxi` 是 New 3DS 版本**。老机必须用
  `sysmod/3dslive-old.cxi`；正常流程是让启动器从 RomFS 自行安装，手工往 SD 拷那一个文件时别抄错。
  两份 CXI 的 build ID 分别在 `sysmod/build/3dslive/module_id.h` 与 `.../3dslive-old/module_id.h`。
- **Windows 换行**：`.gitattributes` 让 `Makefile`、`*.c`、`*.h`、`*.s`、`*.rsf` 用 LF；提交时若看到整
  文件 diff 先检查行尾。
- 本机沙箱下 MSYS2 进程可能报 `couldn't create signal pipe, Win32 error 5`，以及 `make check` 里嵌套
  运行 msys 版测试会报 `NtCreateDirectoryObject(... BaseNamedObjects\msys-2.0S5 ...)`。绕过办法是直接
  从 PowerShell 逐个运行 `live/build/native-tests/test_*.exe`。
- 掌机侧内存紧张：`allocate()` 只允许 ≤16 MiB 且最多 8 个 arena，SYSTEM 区永远保留 4 MiB。
  加缓冲前先想清楚谁释放；`live_stop()` 之后由调用方 `release_arenas()`。

## 7. 文档索引

| 文件 | 内容 |
| --- | --- |
| `README.md` / `INSTALL.md` | 用户视角：安装、首次投屏、通知灯、画质档位、Old 3DS 首次试播 |
| `docs/DEVELOPMENT.md` | 目录职责、构建、打包、测试与参考 |
| `docs/3DS_ARCHITECTURE.md` | 模块拆分历史 + **Old 3DS 单上屏灰度设计与取值** |
| `docs/CODING_STYLE.md` | 3DS 端 C 规范 |
| `docs/PROTOCOL.md` | 标签速查（`R16C`/`R23C`/`R17A`/`R19A`/`R3FB` 等） |
| `live/docs/PROTOCOL.md` | 逐字段协议权威说明（状态、配置、媒体、音频、计时报告） |
| `docs/CI.md` / `docs/RELEASE.md` | GitHub Actions 与发版流程、`MODELS_TAG` 说明 |
| `live/qt/README.md` | 播放器操作、画质增强、录制与 RTSP |
| `live/docs/HARDWARE-1.2.8.md`、`SOURCE-QUALITY.md`、`SUPER-RESOLUTION.md` | 真机测量与画质评估报告（含当时的输入与条件） |
| `docs/android/DESIGN.md`、`docs/android/UI-SPEC.md` | Android 架构与界面规格 |
| `docs/CREDITS.md` | 上游项目与第三方许可 |
