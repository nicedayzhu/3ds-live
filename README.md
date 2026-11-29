<p align="center">
  <img src="live/qt/assets/3ds-live.png" width="104" height="104" alt="3DS Live 应用图标">
</p>

<h1 align="center">3DS Live</h1>

<p align="center">把 Nintendo 3DS 的画面无线投到 Windows 电脑。Old 3DS 可看上屏灰度画面，New 3DS 可看彩色双屏、听游戏立体声。</p>
<p align="center"><img src="docs/images/platforms.svg" width="392" alt="支持 Nintendo 3DS 系列掌机和 Windows x64，项目采用 MIT 许可"></p>
<p align="center"><a href="INSTALL.md">安装与首次投屏</a> · <a href="live/qt/README.md">Windows 播放器</a> · <a href="android/README.md">Android 接收端</a></p>

## 支持机型与投屏效果

| 掌机 | 传到播放器的画面 | Windows 目标帧率 | 游戏声音 |
| --- | --- | --- | --- |
| Old 3DS、Old 3DS XL / LL、2DS | 仅上屏，原生 400×240 灰度 | 默认 15 FPS，可选 20 FPS 实验档 | 无 |
| New 3DS、New 3DS XL / LL、New 2DS XL / LL | 彩色双屏，上屏 400×240、下屏 320×240 | 默认 30 FPS | 立体声，默认开启 |

### Old 3DS 真机效果

<p align="center">
  <a href="docs/images/old3ds-home.jpg"><img src="docs/images/old3ds-home.jpg" width="402" alt="Old 3DS 在 HOME 菜单中选中 Homebrew Launcher，Windows 播放器显示灰度上屏，底栏显示源 15.0 FPS、补帧关"></a>
</p>

图中是 Windows 播放器收到的 Old 3DS 上屏。掌机保留全部 400×240 像素，每个像素取 4 位亮度（16 级灰度）后编码为 JPEG。

同一台 Old 3DS 连接 Windows 播放器，关闭 PC 画质增强和补帧，每档各测 100 秒。默认 15 FPS 档平均每秒收齐 **14.56 帧**，20 FPS 实验档为 **14.70 帧**。这次提高目标帧率的收益很小，首次投屏可从默认档开始。不同游戏和无线环境下的表现需分别测量。[实测条件与收帧记录](docs/3DS_ARCHITECTURE.md#老机真机收帧记录)

### New 3DS 真机效果

<p align="center">
  <a href="docs/images/home-homebrew.png"><img src="docs/images/home-homebrew.png" width="248" alt="Windows 播放器显示真机 HOME 菜单，选中 Homebrew Launcher"></a>
  <a href="docs/images/home-mario-maker.png"><img src="docs/images/home-mario-maker.png" width="248" alt="同一台掌机选中《Super Mario Maker for Nintendo 3DS》，下屏显示软件列表"></a>
  <a href="docs/images/home-mario-kart.png"><img src="docs/images/home-mario-kart.png" width="248" alt="同一台掌机选中《马力欧卡丁车 7》，上屏显示游戏标题和赛车"></a>
</p>

在掌机 HOME 菜单中选中 Homebrew Launcher、《超级马力欧创作家》或《马力欧卡丁车 7》时，上屏会显示对应软件。这三张图直接截自接收真机推流的 Windows 播放器，点击可查看原图。

## 第一次投屏

需要已启用 Luma3DS 外部系统模块的掌机，以及一台 **Windows x64** 电脑。掌机连 Wi-Fi，电脑可以用网线或 Wi-Fi 接入同一路由器。

1. **电脑上打开播放器。** 完整解压发布包，双击 `Windows/3DS-Live.exe`。
2. **掌机上打开 3DS Live。** 使用 Homebrew Launcher 时复制包内 `SD/3ds/` 下的程序，想从 HOME 菜单打开则安装 `3ds-live.cia`。两种启动器都会按机型自动安装对应的直播模块。
3. **在「准备就绪」画面按 R + SELECT。** 两端会自动发现对方。看到「正在投屏」后，按 **START** 退出启动器即可进入游戏。再按一次 **R + SELECT** 停止投屏。

如何启用 Luma3DS 外部系统模块、更新程序、看懂通知灯或排查连接，见[图文使用指南](INSTALL.md)。

## 看双屏、调画质、保存片段

<p align="center">
  <a href="docs/images/mk7-race.png"><img src="docs/images/mk7-race.png" width="320" alt="《马力欧卡丁车 7》真机比赛画面，上屏显示海滨赛道，下屏显示排名和地图"></a>
  <a href="docs/images/windows-player.png"><img src="docs/images/windows-player.png" width="320" alt="Windows 播放器回放《马力欧卡丁车 7》的另一段比赛，底栏可见播放状态"></a>
</p>

《马力欧卡丁车 7》比赛中，上屏看赛道，下屏看排名、道具和对手位置。左图是掌机传出的原尺寸双屏，右图是另一段真机比赛在播放器中的回放。

- **双屏与声音。** New 3DS 可以同时看上屏动作和下屏地图，在电脑上听游戏立体声。掌机或电脑更换局域网 IP 后会重新连接。
- **画质与流畅度。** New 3DS 上的运动游戏可从均衡档的 Q70、30 FPS、固定 2 MB/s 起步，静态文字和细纹理可试高清档的 Q80。JPEG 质量、目标帧率和带宽都能单独选择。PC 端可按需开启 FBCNN 去块、2× 超分或补帧。[播放器操作说明](live/qt/README.md)
- **录制与直播。** 按 **Ctrl+R** 可在电脑上保存 MP4。要将画面接入 OBS，可以通过现有 RTSP 服务输出。

## 致谢与许可 · Credits

感谢 **BolgarMaxym97** 开发 **3ds-recorder**。3DS Live 的掌机端沿用了上游的后台系统模块、双屏 DMA 采集和 DSP 立体声采集。**nicedayzhu** 在此基础上开发了双屏 Live 分支，并将其整理为本独立项目。[3ds-recorder 上游](https://github.com/BolgarMaxym97/3ds-recorder) · [Live 分支](https://github.com/nicedayzhu/3ds-recorder/tree/feature/dual-screen-live)

独立项目由 nicedayzhu 维护，采用 MIT 许可。掌机开发工具、JPEG 编码器、播放器依赖、字体和画质模型的作者与许可见完整致谢。[项目许可](LICENSE) · [完整致谢](docs/CREDITS.md) · [开发与构建](docs/DEVELOPMENT.md)
