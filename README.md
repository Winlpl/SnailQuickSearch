<div align="center">

# 蜗牛快搜（SnailQuickSearch）

**简体中文** | [English](README_EN.md)

**跨平台本地文件即时搜索工具** —— Windows / Linux / macOS 共用一套源码，输入即搜、全盘索引、内置可编程插件系统。

[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-2f81f7)](#-下载)
[![C++](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](#构建)
[![Qt](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)](#构建)
[![License](https://img.shields.io/badge/license-MITNC--1.0-red)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Winlpl/SnailQuickSearch?color=3fb950)](https://github.com/Winlpl/SnailQuickSearch/releases/latest)
[![CI](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml/badge.svg)](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml)
[![Discussions](https://img.shields.io/badge/Discussions-参与讨论-2f81f7?logo=github)](https://github.com/Winlpl/SnailQuickSearch/discussions)
[![Contributing](https://img.shields.io/badge/Contributing-welcome-3fb950)](CONTRIBUTING.md)

[**⬇ 下载最新版**](https://github.com/Winlpl/SnailQuickSearch/releases/latest) · [官网](https://www.xunjieso.com/) · [搜索引擎 xunjieso](https://github.com/Winlpl/xunjieso)

![蜗牛快搜演示：分组统计、图片预览与按大小排序](assets/demo.gif)

<sub>演示使用虚构的 `D:\SnailDemo` 示例目录，全部文件均为演示素材。</sub>

</div>

---

## 🗣️ 一句话就能调起全部功能

打一个 `@`，然后直接说人话。`@一句话:` 会把你说的那句话当场拆成普通条件胶囊（时间 / 格式 / 大小 / 路径 / 名字特征 / 正文 / 属性 / 包含 / 统计 / 分组 / 排序），拆出来的条件一颗颗排在后面，**一颗颗看得见、点 `∨` 能换值、也能手改**。

| 想干什么 | 直接这么说 |
|---|---|
| 按名字、按位置找 | `桌面的扫描件` · `D盘里的视频` · `除C盘外` · `文件名包含中文和不包含数字` |
| **搜文件正文** | `里面写着TODO的文件` · `提到预算的文件` · `内容不含水印` |
| 按时间找 | `我老婆昨晚下载的` · `三年没动过的文件` · `国庆那七天` · `入秋以后` |
| 按大小、格式找 | `几十兆的视频` · `一个半G以上` · `空文件` · `4K的电影` · `图片以外的其他都要` |
| **分组 / 查重** | `每种格式有多少个` · `重复文件,至少3份` · `按月份分组` · `哪些目录最占地方` |
| **数一数** | `每个文件夹里有多少个图片` · `统计视频总大小` |
| 排序 | `按大小排序` · `以修改时间倒序` · `按扩展名排序` · `从旧到新` |
| 手写兜底 | 打 `@` 弹出全部档位清单（继续打字即过滤、`↑↓` 挑、`Enter` 接受）；也可手写 `@SQL:SELECT …` 或切换五种搜索模式 |

> `@一句话` 是本地规则解析器，不是大模型：你说的原话、文件名、正文片段都不出这台机器。读不懂的字会标红并说明哪里没读懂，不瞎猜。

## 🖼️ 界面一览

| 分组统计 + 饼图 | 图片预览 |
| :---: | :---: |
| ![分组统计](assets/screenshot-group.png) | ![图片预览](assets/screenshot-preview.png) |

## ✨ 特性一览

- **输入即搜** —— 打字的同时出结果，无防抖延迟；支持多窗口和托盘常驻。
- **五种搜索模式** —— 通配符（关键词，内置拼音首拼/全拼）、正则（PCRE2）、SQL（PostgreSQL 语法，只读 SELECT）、Lua 过滤、Lua 执行，也可保存自定义模式。
- **一句话与条件胶囊** —— `@一句话:` 中文自然语言拆句；`@文件名:`、`@修改时间:`、`@路径:`、`@分组:`、`@统计:` 等条件胶囊与主搜索词自由组合，可追加、可改值。
- **分组与统计** —— `@分组:` 把列表变成可展开的组树，预览面板同步画出饼图；`@统计:` 把「有多少个 / 加起来多大」变成一列并可排序。
- **结果预览** —— 右侧预览面板支持图片、纯文本、Markdown、PDF 首页、视频首帧、音频标签与封面等格式，支持灯箱查看。
- **插件系统** —— 内置 AI 助手、MCP 服务、everything 兼容服务、媒体预览、批量重命名、空间地图、快捷筛选、保存的搜索、SQL 生成器、类型统计、卷信息、常用位置、侧栏分组、Lua 图表等插件。
- **Lua 图表 / 自绘搜索小程序** —— 在 `plugins/lua-chart/data/scripts/` 写自己的 Lua 脚本统计当前结果，用 `draw.rect/line/polyline/circle/pie/text/input` 发绘图指令自绘整块图表或可交互小程序页：☰ 菜单「图表视图」子菜单列出全部可用脚本，点一项就在搜索框写上 `@图表:脚本名.lua` 胶囊并进入整块视图（也可在 `@` 候选或胶囊下拉里选，或用 `@图表:` 手动输入文件名回车）。脚本每窗口常驻一份 Lua 状态机，全局变量跨搜索保留（`on_search(files, view, draw)` 每轮搜索完成后自动执行）。脚本还可通过 `on_event(ev, view, draw)` 响应鼠标移入/移出/点击/右键/滚轮/双击与自绘输入框事件，用 `search.run(条件)` 重新触发搜索（内置示例：大小分布.lua、时间线.lua、API参考.lua 等；主题化整页样式：极光驾驶舱.lua、琥珀编目.lua、琉璃画廊.lua、家庭媒体库.lua，可在「图表视图」菜单里直接挑选替换默认页面）。
- **多语言界面** —— 简体中文、繁体中文、English、한국어、Bahasa Melayu、ไทย 共 6 种界面语言。
- **本地运行** —— 索引、搜索与拆句都在本机完成，不依赖联网；AI 助手是可选插件，不装也不影响任何搜索能力。
- **系统集成** —— 支持 `snailsearch://` URL 协议唤起搜索，支持资源管理器右键菜单与随系统启动。
- **三端索引** —— 索引与查询由 [xunjieso](https://github.com/Winlpl/xunjieso) 引擎完成；Windows 支持 NTFS MFT 全盘索引与 USN 增量同步，Linux/macOS 使用目录遍历。

## 📥 下载

到 [Releases](https://github.com/Winlpl/SnailQuickSearch/releases/latest) 下载对应平台的压缩包，解压即用：

| 平台 | 压缩包 | 启动 |
|---|---|---|
| Windows 10/11 x64 | `SnailQuickSearch-<版本>-windows-x64.zip` | 解压后运行 `snailqt.exe` |
| Linux x64 | `SnailQuickSearch-<版本>-linux-x64.tar.gz` | 解压后运行 `snailqt.sh` |
| macOS x64 | `SnailQuickSearch-<版本>-macos-x64.zip` | 解压后打开 `snailqt.app` |

> 运行环境：Windows 包已内置所需的 VC++ 运行库，无需另行安装。Linux 包面向 Ubuntu 22.04+ / Debian 12+ / Fedora 36+ 等同代或更新的 64 位桌面发行版（glibc ≥ 2.34），Qt 与常用运行库均已随包附带。macOS 包为 Intel x64（Apple Silicon 可通过 Rosetta 2 运行），最低 macOS 11；应用为本地签名，首次打开若提示“无法验证开发者”，请右键 `snailqt.app` 选「打开」，或执行 `xattr -dr com.apple.quarantine snailqt.app`。
>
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
| `assets/` | README 演示图与项目封面 |

## 💬 参与讨论

- 有问题、想法或使用反馈：欢迎到 [Discussions](https://github.com/Winlpl/SnailQuickSearch/discussions) 交流（Announcements、General、Ideas、Q&A、Show and tell、Polls）。
- 遇到可复现的 Bug：请到 [Issues](https://github.com/Winlpl/SnailQuickSearch/issues) 提交，并附上系统版本与复现步骤。
- 想参与改进：请先阅读 [CONTRIBUTING.md](CONTRIBUTING.md)，参与社区即表示同意遵守 [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)。
- 更多帮助入口见 [SUPPORT.md](SUPPORT.md)；安全漏洞请按 [SECURITY.md](SECURITY.md) 私密报告，不要公开提交 Issue。

## 许可证

本项目自有代码采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)（基于 MIT 的源代码可用许可，非 OSI 开源许可证）。第三方组件遵循各自许可证，详见 `third_party/` 内的许可文件。