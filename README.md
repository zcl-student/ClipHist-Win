# ClipHist

Windows 10/11 x64 的便携式剪贴板历史管理器。单文件、免安装、无网络访问。

> English: ClipHist is a portable clipboard history manager for Windows 10/11 (x64). It captures text and images, preserves common clipboard formats (HTML / RTF / HDROP / DIB), and stores everything locally. It does not access the network.

![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-0078D4)
![License](https://img.shields.io/badge/license-MIT-green)
![Version](https://img.shields.io/badge/version-1.0.0-7c3aed)

![ClipHist 面板](docs/screenshot.png)

## 功能

- 文本与图片历史，支持搜索、六类筛选、日期分组和双栏预览。
- 格式背包：复制 Excel / Word / 网页 / 资源管理器文件时，同时保存 DIB、HTML、RTF、HDROP，粘回去保持原格式。
- 记录来源应用、删除撤销、暂停记录、敏感剪贴板格式过滤。
- 液态玻璃面板：1/8 采样、双线性放大、拖动时按新位置重新采样。
- 多显示器：面板出现在鼠标所在屏幕的工作区右下角。
- 单文件便携，数据只写 `%APPDATA%\ClipHist\`。

## 界面

运行 `ClipHist.exe`，点击托盘图标打开面板。上图是深色主题的示例截图，剪贴板内容已模糊处理。当前版本刻意只做鼠标操作：没有全局热键，也没有 ↑↓ / Enter / Esc 键盘导航。

## 使用

1. 启动 `ClipHist.exe`，托盘出现剪贴板图标。
2. 正常复制文本或图片，历史会自动记录。
3. 点击托盘图标打开面板；单击条目预览，点「复制到剪贴板」或「粘贴」回到原窗口。
4. 托盘菜单 / 设置里可以暂停记录、清空全部、打开数据目录。

## 数据与隐私

数据目录：`%APPDATA%\ClipHist\`

| 文件 | 说明 |
|---|---|
| `history.dat` | 当前历史（CLIPHS2） |
| `history.bak` | 上一版历史，主文件读不出来时回退 |
| `src.dat` | 来源应用记录 |
| `tray.log` | 托盘与自检日志，超过 256KB 自动重写 |
| `dump.bmp` | `/dump` 离屏自检产物，可删除 |

- **无网络访问**：程序不导入 `ws2_32` / `winhttp` / `wininet` 等网络库。
- **明文存储**：`history.dat` 目前是 UTF-16 明文，没有加密。不要用它保存密码、密钥等敏感内容。
- **敏感格式过滤**：识别 `ExcludeClipboardContentFromMonitorProcessing`、`CanIncludeInClipboardHistory=0`、`Clipboard Viewer Ignore`。
- **暂停记录**：托盘菜单 / 设置里可临时暂停，重启后恢复。
- **清空**：托盘菜单「清空全部」，或退出程序后删除 `%APPDATA%\ClipHist\`。

## 构建

### 依赖

- Windows 10 / 11 x64
- Python 3.8+
- MinGW-w64（需要 `gcc.exe`、`g++.exe`、`windres.exe`）

### 编译

```powershell
$env:MINGW_BIN = "C:\msys64\mingw64\bin"
python build.py
```

`MINGW_BIN` 未设置时，脚本会依次尝试 `MINGW_HOME\bin`、`E:\mingw64\bin` 和 PATH 里的 `gcc`。产物在 `dist\ClipHist.exe`。

### 自检

```powershell
powershell -ExecutionPolicy Bypass -File tests\smoke_test.ps1
```

检查 PE 架构、GUI 子系统、VERSIONINFO、导入表和可选的 `/dump` 离屏渲染。CI 使用 `-SkipRun`，只跑静态项。

### 打包发布

```powershell
powershell -ExecutionPolicy Bypass -File tools\package_release.ps1
```

生成 `dist\release\ClipHist-<version>-win64.zip` 和 `SHA256SUMS.txt`，压缩包内含 exe、README、LICENSE、CHANGELOG、SECURITY。

## 持续集成

- `.github/workflows/build.yml`：push / PR 构建 + smoke test + 上传 artifact。
- `.github/workflows/release.yml`：推送 `v*` 标签时构建、打包并创建 GitHub Release。

## 已知限制

- 纯鼠标操作，没有全局热键和键盘导航。
- 仅中文界面。
- 不支持 P3 / HDR 输出；分层窗口按 sRGB 处理。
- 材质参数（模糊强度、通透度、高光、色散）不持久化，重启回默认。
- 未做代码签名，首次运行可能触发 SmartScreen。
- 历史上限 800 条 / 64MB；图片按原始 DIB 存储，没有做 PNG 压缩。
- 单实例运行；没有云同步 / 导出功能。

## 命名说明

本项目是 Windows 原生剪贴板工具，与 Wayland 的同名项目 `cliphist` 无关联。

## 许可证

MIT，见 [LICENSE](LICENSE)。
