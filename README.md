# 蜗牛快搜（SnailQuickSearch）

跨平台本地文件即时搜索工具，使用 Qt 6 编写的桌面宿主，Windows、Linux、macOS 共用一套源码。MIT 许可，开源免费，自愿赞助。

官网：<https://www.xunjieso.com/>  
搜索引擎：[Winlpl/xunjieso](https://github.com/Winlpl/xunjieso)

## 特点

- **输入即搜**：打开窗口直接打字，结果实时跟随；支持多窗口和托盘常驻。
- **五种搜索模式**：通配符（关键词）、正则（PCRE2）、SQL（PostgreSQL 语法，只读 SELECT）、Lua 过滤、Lua 执行，也可保存自定义模式。
- **条件胶囊**：在搜索框输入 `@` 添加 `文件名:`、`修改时间:`、`路径:` 等条件，与主搜索词组合过滤。
- **结果预览**：右侧预览面板支持图片、纯文本、Markdown、PDF 首页、视频首帧、音频标签与封面等格式，支持灯箱查看。
- **插件系统**：内置 AI 助手、MCP 服务、everything 兼容服务、媒体预览、批量重命名、空间地图、快捷筛选、保存的搜索、SQL 生成器、类型统计、卷信息、常用位置、侧栏分组等插件。
- **多语言界面**：简体中文、繁体中文、English、한국어、Bahasa Melayu、ไทย 共 6 种界面语言。
- **系统集成**：支持 `snailsearch://` URL 协议唤起搜索，支持资源管理器右键菜单与随系统启动。
- **三端索引**：索引与查询由 [xunjieso](https://github.com/Winlpl/xunjieso) 引擎完成；Windows 支持 NTFS MFT 全盘索引与 USN 增量同步，Linux/macOS 使用目录遍历。

> Windows 下全盘索引需要管理员权限；标准权限可在「设置 → 索引」中添加常用文件夹或分区索引。

## 构建

需要 CMake 3.24+、C++20 编译器，以及 Qt 6.5+ 的 Core、Gui、Widgets、Network 模块。
搜索引擎放在本仓库同级的 `../xunjieso`，或通过 `-DXJS_ENGINE_DIR=<引擎目录>` 指定。
运行时产物默认输出到 `../输出/<平台>/`，可通过 `-DXJS_OUTPUT_DIR=<目录>` 修改。

### Windows

```powershell
$env:QT_ROOT = 'C:\Qt\6.8.3\msvc2022_64'
cmake --preset windows-x64
cmake --build build/windows-x64 --config Release --target snailqt --parallel 8
```

也可以显式配置：

```powershell
cmake -S . -B build/windows-x64 -G "Visual Studio 17 2022" -A x64 `
      -DCMAKE_PREFIX_PATH=<Qt6 目录>
cmake --build build/windows-x64 --config Release --target snailqt --parallel 8
```

打包运行时需用 `windeployqt` 部署 Qt 运行库与平台插件。

### Linux

```bash
cmake --preset linux-x64
cmake --build build/linux-x64
```

### macOS

```bash
cmake --preset macos-arm64
cmake --build build/macos-arm64
```

## 目录结构

| 目录 | 内容 |
|---|---|
| `应用/` | 应用服务与启动流程 |
| `核心/` | 配置、自然语言解析、核心数据结构 |
| `界面/` | 主窗口与界面组件 |
| `绘图/` | 皮肤与绘制相关代码 |
| `平台/` | 三平台宿主适配与引擎桥接 |
| `插件/` | 随仓库编译的运行期插件 |
| `资源/` | 图标与种子资源（皮肤、语言包、默认配置） |
| `测试/` | 核心回归与部署检查 |
| `third_party/` | 第三方组件及许可文件 |

## 许可证

本项目采用 [MIT License](LICENSE)。第三方组件遵循各自许可证，详见 `third_party/` 内的许可文件。