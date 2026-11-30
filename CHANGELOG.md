# Changelog

## 1.0.0 - 2026-12-01

首个公开发布基线。

### 功能

- 文本 / 图片剪贴板历史，搜索、六类筛选、日期分组、双栏预览、来源应用、删除撤销、暂停记录。
- 格式背包：DIB / HTML / RTF / HDROP 原样保存与回放。
- 敏感剪贴板格式过滤：`ExcludeClipboardContentFromMonitorProcessing`、`CanIncludeInClipboardHistory=0`、`Clipboard Viewer Ignore`。
- 液态玻璃面板：1/8 采样、手写双线性放大、棱镜边、拖动重采样、多显示器定位。
- 状态栏存储计量、类型筛选计数、页脚分类统计。

### 数据

- `CLIPHS2` 历史格式，兼容读取 `CLIPHS1`。
- 原子替换 + `history.bak` + 单条内容 hash 校验 + 累计 64MB 配额。
- 主文件读失败自动回退 `history.bak`。
- `src.dat` 改为 tmp + 原子替换。

### 修复

- 修复写回剪贴板时的 2 字节堆越界。
- 修复来源应用串台、右键菜单目标错位、删除后下标失效。
- 修复第 65 行起鼠标点不中、滚动后点击选错行。
- 修复 DPI 变化后 EDIT 字体句柄失效。
- 修复拖动时玻璃背景像贴纸、主题切换颜色不刷新、左下角亮色凸块。

### 工程

- 增加 `VERSIONINFO` 1.0.0.0。
- 增加 `LICENSE`（MIT）、`README.md`、`SECURITY.md`、`.gitignore`。
- 增加 `tests/smoke_test.ps1` 与 GitHub Actions 构建 / 发布工作流。
- 增加 `tools/package_release.ps1`，输出 zip + `SHA256SUMS.txt`。
- `build.py` 支持 `MINGW_BIN` / `MINGW_HOME` 环境变量，并在 PATH 中回退查找 gcc。

### 已知限制

- 纯鼠标操作，没有全局热键和键盘导航。
- `history.dat` 明文存储，没有 DPAPI 加密。
- 仅中文界面；未签名；材质参数不持久化。
