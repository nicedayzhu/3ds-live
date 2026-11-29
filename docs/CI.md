# GitHub Actions 构建与发布

## 工作流

- 向 `main` 推送提交或打开 PR 时，`.github/workflows/ci.yml` 运行协议测试、kernel style 检查、3DS 构建和 Android APK 构建。
- `.github/workflows/release.yml`：`v*.*.*` 标签触发正式发布，也可以手动输入已有标签重建。

## Windows 后端

GitHub 托管 runner 使用 **DirectML/CPU** 后端，不包含 TensorRT plan。Release 页面的
Windows 包就是这一标准版本。

TensorRT 版依赖本机 CUDA/TensorRT 和为本机 GPU 生成的 plan，由本地构建：

```powershell
.\live\qt\build.ps1 -QtSdk .toolchains\qt\6.10.3\msvc2022_64 `
  -Models D:\path\to\models `
  -TensorRT -AccelerationDirectory D:\path\to\acceleration
```

同一输出目录后续本地构建会沿用清单中的 TensorRT 加速文件，显式指定 `-TensorRT:$false` 可切换到 DirectML。GitHub Actions 默认使用 DirectML。

准备好同版本掌机产物和 `dist/3DS-Live-<version>-Android-arm64.apk` 后，运行 `./scripts/package.ps1 -LocalTensorRT`，生成含 TensorRT 播放器的 `dist/3DS-Live-<version>-All-Platforms.zip` 及对应的 `.sha256`。

需要 TensorRT 版本时联系作者 [@nicedayzhu](https://github.com/nicedayzhu)，不通过
GitHub Actions 发布第二包。

## 版本与模型

正常发版只需运行 `scripts/bump-version.ps1` 并推送标签，见 [RELEASE.md](RELEASE.md)。

Windows 构建从仓库变量 `MODELS_TAG` 指向的 Release 获取模型，默认 `v0.1.13`；只有模型变化时才更新该变量。

## 发布产物

发布工作流使用 `scripts/package.ps1 -ReleaseDirectML` 生成两个 ZIP，验证掌机启动器内嵌的 Old / New 模块、Windows 程序版本与文件清单，并回读归档。GitHub Release 提供以下下载。

- `3DS-Live-<version>-All-Platforms-DirectML.zip`（Windows DirectML/CPU 播放器、Android APK、掌机 3DSX / CIA 和离线指南）
- `3DS-Live-<version>-SD.zip`（解压到 SD 卡根目录，启动器按机型安装模块）
- `3DS-Live-<version>-Android-arm64.apk`
- `3ds-live.3dsx`
- `3ds-live.cia`
- 两个 ZIP 各自的 `.sha256`，以及覆盖两个 ZIP、APK、3DSX 和 CIA 的 `checksums-<version>.txt`

## 本地验证

可将公开版播放器构建到单独的目录，与本地 TensorRT 测试包并存。

```powershell
.\live\qt\build.ps1 -QtSdk .toolchains\qt\6.10.3\msvc2022_64 `
  -Models D:\path\to\models -TensorRT:$false `
  -BuildDirectory live\build\directml-cmake -OutputDirectory live\build\directml-player
```

启动 `live\build\directml-player\3DS-Live.exe`，在 F12 性能页查看实际使用的后端。
