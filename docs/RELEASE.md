# 发布流程

正常发版不需要修改或新增 GitHub Actions workflow。

## 1. 提升版本

```powershell
pwsh -File scripts/bump-version.ps1 0.1.14
```

会同步：

- 根目录 `VERSION`
- `android/pubspec.yaml` 的 `version: x.y.z+build`
- `android/lib/version.dart` 的开发默认值

## 2. 提交并打标签

```powershell
git add -A
git commit -m "release: 0.1.14"
git tag -a v0.1.14 -m "3DS Live 0.1.14"
git push origin main
git push origin v0.1.14
```

推送到 `main` 会运行 CI。推送与 `VERSION` 对应的 `v0.1.14` 标签后，Release 工作流构建三个平台，使用 `scripts/package.ps1 -ReleaseDirectML` 生成公开完整包和掌机 SD 包。工作流校验两个 ZIP，再将它们与独立的 APK、3DSX、CIA 及校验文件一并发布。完整包的 Windows 播放器使用 DirectML/CPU。

需要重建已有 Release 时，在 Actions → Release → Run workflow 中选择要构建的分支或标签，输入已有的目标标签。所选源码的 `VERSION` 必须与目标标签一致。重跑会替换同名资产，保留已有的发行说明。

## 3. 模型版本

Windows 构建需要 ONNX 模型。它从 Actions 仓库变量 `MODELS_TAG` 指向的 Release 下载模型：

```text
MODELS_TAG=v0.1.13
```

默认是 `v0.1.13`。只有模型文件变化时才改这个变量：

```text
Settings → Secrets and variables → Actions → Variables → MODELS_TAG
```

普通应用升级可继续使用原模型。工作流优先读取模型来源 Release 中的 `*-All-Platforms-DirectML.zip`，也支持 `v0.1.13` 使用的 `*-Windows-x64-New3DS.zip`。Windows 构建会按 `live/qt/models.sha256` 校验模型。
