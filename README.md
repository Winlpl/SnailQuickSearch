<div align="center">

<img src="assets/social-preview.png" alt="蜗牛快搜 SnailQuickSearch — 跨平台本地文件即时搜索" width="100%">

# 蜗牛快搜（SnailQuickSearch）

**把硬盘变成一个随打随出的本地搜索引擎。**

Windows / Linux / macOS 共用一套源码 · 输入即搜 · 全盘索引 · 中文自然语言条件 · 分组统计 · 可编程插件系统

**免费使用 · 无广告 · 无内购 · 全部功能可用 · 本地运行**

[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-2f81f7)](#-下载)
[![C++](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](#构建)
[![Qt](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)](#构建)
[![Free](https://img.shields.io/badge/free-免费使用-3fb950)](#-下载)
[![License](https://img.shields.io/badge/license-MITNC--1.0-red)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Winlpl/SnailQuickSearch?color=3fb950)](https://github.com/Winlpl/SnailQuickSearch/releases/latest)
[![CI](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml/badge.svg)](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml)
[![Discussions](https://img.shields.io/badge/Discussions-参与讨论-2f81f7?logo=github)](https://github.com/Winlpl/SnailQuickSearch/discussions)
[![Contributing](https://img.shields.io/badge/Contributing-welcome-3fb950)](CONTRIBUTING.md)

[**⬇ 下载最新版**](https://github.com/Winlpl/SnailQuickSearch/releases/latest) · [**🌐 官网**](https://www.xunjieso.com/) · [**📚 文章与教程**](https://www.xunjieso.com/articles) · [**⚙ 搜索引擎 xunjieso**](https://github.com/Winlpl/xunjieso)

![蜗牛快搜演示：一句话条件、分组统计、图片预览与即时搜索](assets/demo.gif)

<sub>演示使用虚构的示例目录，全部文件均为演示素材。</sub>

</div>

---

## ⚡ 为什么选择蜗牛快搜

| 你在意的 | 蜗牛快搜做到的 |
|---|---|
| **快，没有等待感** | 输入即搜、无防抖延迟；全盘索引常驻内存，百万级文件也能流畅滚动、即时出结果。 |
| **懂人话，不用背语法** | 打一个 `@` 直接说中文：`@一句话:` 当场拆成时间、格式、大小、路径、正文、属性、分组、统计、排序等条件胶囊，颗颗可见、可改、可换值。 |
| **搜得深，不止文件名** | 文件名、路径、拼音首字母/全拼、扩展名、时间、大小、属性、文件正文一次搜全；正文命中片段高亮并标出行号，右侧预览同步定位。 |
| **看得清，还能算明白** | 分组树 + 饼图、统计列、重复文件、目录占用、交互式地图空间、Lua 图表脚本，把搜索结果直接变成磁盘分析报告。 |
| **能扩展，玩法没有上限** | 随包自带批量重命名、Lua 图表、文件类型统计、AI 助手；更多插件（MCP 服务、Everything 兼容服务、磁盘活动、空间地图等）可在插件商城一键在线安装，还可以用 Lua 写自己的自绘搜索小程序。 |
| **稳、私密、跨平台** | 索引、搜索、拆句全部在本机完成，不依赖联网；Windows / Linux / macOS 同一套 C++20 + Qt 6 源码，界面全自绘，支持多窗口与多语言。 |
| **免费、无套路** | 全部功能免费使用，无广告、无内购、无需购买授权；源码公开（MIT + NO CLAUDE，MITNC-1.0）。 |

## ⚡ 性能实测

> 引擎独立进程实测，不含界面绘制；测试环境 AMD Ryzen 7 7700（8 核 16 线程）/ 32 GB / Windows 11，真实索引库 168.32 MiB、6,413,892 条记录。完整分项与口径见 [引擎性能实测](https://github.com/Winlpl/xunjieso#性能实测)。

| 项目 | 实测 |
|---|---:|
| 首次索引（D 盘全盘 NTFS MFT，管理员） | **5.81 秒 / 2,598,901 条**（约 44.7 万条/秒） |
| 索引加载 | **0.82～1.08 秒** |
| 常驻内存（引擎自报 / 进程专用） | **409.90 MiB / 426.50 MiB** |
| 精确文件名 `README.md` | **19 ms**（6,517 条） |
| 中间模糊 `*报告*` | **8 ms**（183 条） |
| 正则 `\.exe$` | **27 ms**（25,920 条） |
| 拼音搜索 `baogao` / `bg` | **18 ms / 17 ms** |
| 全量结果 `*`（641 万条） | 查询 **47 ms**；全部 ID **3.3 ms**；全部路径 **2.31 秒** |
| 增量同步（USN 新建文件） | **15～124 ms 进库 / 14～234 ms 可搜** |
| 空闲 CPU（16 逻辑核整机） | **约 0.02%～0.03%** |

## 🖼️ 一眼看懂它能做什么

| 分组统计 + 饼图 | 正文搜索 + 命中片段 |
| :---: | :---: |
| ![分组统计与饼图](assets/screenshot-group.png) | ![正文搜索与命中片段](assets/screenshot-content.png) |
| 按扩展名、文件夹、时间、大小或重复文件分组，右侧自动画出饼图，一眼看清构成。 | 直接搜文件里的字：命中片段高亮、标明行号，右侧预览同步定位。 |

| 选中即预览 | 地图空间（Lua 图表脚本） |
| :---: | :---: |
| ![选中即预览](assets/screenshot-preview.png) | ![地图空间](assets/screenshot-space-map.png) |
| 图片、文本、Markdown、PDF 首页、视频首帧、音频封面……不打开文件先看内容，F4 开关，灯箱看图。 | 递归嵌套矩形树图展示目录与文件占用，悬停高亮、点击下钻，支持键盘与滚轮交互。 |

<div align="center">

![插件商城](assets/screenshot-market.png)

<sub>插件商城：浏览、启用、配置与在线安装社区插件。</sub>

</div>

## 🗣️ 一句话，就能调起全部功能

把搜索框当成聊天框：打一个 `@`，然后直接说人话。`@一句话:` 会在本地把你说的那句话当场拆成普通条件胶囊（时间 / 格式 / 大小 / 路径 / 名字特征 / 正文 / 属性 / 包含 / 统计 / 分组 / 排序），**一颗颗看得见、点 `∨` 能换值、也能手改**。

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

## 🔍 搜索能力：从文件名到正文，一处搜全

- **输入即搜** —— 打字的同时出结果，无防抖延迟；多窗口并行，托盘常驻，双击 Ctrl 随时唤起。
- **五种搜索模式** —— 通配符（关键词，内置拼音首拼/全拼）、正则（PCRE2）、SQL（PostgreSQL 语法，只读 SELECT）、Lua 过滤、Lua 执行，也可保存自定义模式。
- **条件胶囊** —— `@分类:`、`@文件名:`、`@扩展名:`、`@路径:`、`@修改时间:`、`@大小:`、`@属性:`、`@文件内容:`、`@排序:`、`@分组:`、`@统计:` 等胶囊与主搜索词自由组合，可追加、可改值、可关闭。
- **正文内容搜索** —— `@文件内容:` 直接在文档里找字，支持纯文本与 Office 文档（`docx` / `xlsx` / `pptx` 与旧版 `doc` / `xls` / `ppt`）正文抽取，结果附命中片段与行号；右侧预览同步高亮，不用逐个打开文件。
- **即时预览** —— 右侧预览面板支持图片、纯文本、Markdown、PDF 首页、视频首帧、音频标签与封面、文件属性等；支持灯箱查看与快捷开关。
- **检索辅助** —— 搜索历史与输入缓存、别名与评分、常用位置、快捷条件、保存的搜索、分类树筛选、结果列表多列排序、虚拟滚动与多选批量操作。

## 📊 分析能力：把搜索结果变成答案

- **分组与统计** —— `@分组:` 把列表变成可展开的组树，预览面板同步画出饼图；`@统计:` 把「有多少个 / 加起来多大」变成一列并可排序，按扩展名、文件夹、修改时间、重复文件（MD5）、目录占用等维度聚合。
- **地图空间** —— 递归嵌套矩形树图，文件夹与文件占用一目了然；支持悬停对应高亮、点击下钻、返回上层、复制路径、定位目录。
- **Lua 图表 / 自绘搜索小程序** —— 在 `plugins/lua-chart/data/scripts/` 写自己的 Lua 脚本统计当前结果，用 `draw.rect/line/polyline/circle/pie/text/input` 发绘图指令自绘整块图表或可交互小程序页：`☰` 菜单「图表视图」子菜单列出全部可用脚本，点一项就在搜索框写上 `@图表:脚本名.lua` 胶囊并进入整块视图（也可在 `@` 候选或胶囊下拉里选，或用 `@图表:` 手动输入文件名回车）。
  - 每个窗口常驻一份 Lua 状态机，全局变量跨搜索保留；`on_search(files, view, draw)` 每轮搜索完成后自动执行。
  - `on_event(ev, view, draw)` 可响应鼠标移入/移出/点击/右键/滚轮/双击与自绘输入框事件，`search.run(条件)` 可重新触发搜索。
  - 内置 13 个脚本：地图空间、时间线、大小分布、目录透视、统计面板、家庭媒体库、极光驾驶舱、琥珀编目、琉璃画廊、文件卡片、文件表格、搜索语法速查、API 参考。
- **磁盘活动（插件商城安装）** —— 实时查看哪些进程、目录和文件正在读写磁盘，追溯「谁读写过谁」，并给出异常行为提醒。

## 🧩 插件系统：随包自带 4 个插件，更多在商城安装

发布包随包自带以下插件，开箱即用：

| 分类 | 随包插件 |
|---|---|
| **搜索与效率** | **批量重命名**（规则链批量改名、预览与撤销） |
| **分析与可视化** | **Lua 图表**（可编程自绘图表与小节点程序）、**文件类型统计**（按分类统计搜索结果，点击即筛选） |
| **界面与信息** | **AI 助手**（用自然语言找文件、读内容、整理操作，Windows / Linux / macOS 三端可用） |

- 其他插件（**MCP 服务**、**Everything 兼容服务**、**磁盘活动**、**空间地图**、**媒体预览**、快捷条件、保存的搜索、常用位置、侧栏分组演示、SQL 生成器、磁盘卷等）请在「插件商城」按需在线安装和更新；仅支持 Windows 的插件（磁盘活动、Everything 兼容服务）只提供 Windows 版本。
- 插件通过公开的宿主插件 SDK 接入：可声明配置、菜单、侧栏、状态栏、预览面板与多窗口能力，支持热加载。
- 不安装额外插件也完全不影响使用：不装也能正常搜索。

## 🎨 体验与系统集成

- **多窗口** —— 每个搜索窗口独立状态、独立视图/皮肤/语言/窗口大小；支持托盘常驻与全局唤起。
- **多语言界面** —— 简体中文、繁体中文、English、한국어、Bahasa Melayu、ไทย 共 6 种界面语言。
- **多套主题皮肤** —— 内置 18 套明暗主题（default、dark、claude、cyber、ferrari、notion、glass 等），支持每窗独立皮肤与实时换肤。
- **高 DPI 与自绘界面** —— 界面全自绘，统一处理高 DPI 缩放、字体排版、圆角与动效；列表虚拟滚动，百万行也跟手。
- **系统集成** —— 支持 `snailsearch://` URL 协议唤起搜索、资源管理器右键菜单、随系统启动。
- **本地优先** —— 索引、搜索与拆句都在本机完成，不依赖联网；AI 助手是可选插件，联网行为由你自己决定。
- **三端索引** —— 索引与查询由 [xunjieso](https://github.com/Winlpl/xunjieso) 引擎完成：Windows 支持 NTFS MFT 全盘索引与 USN 增量同步，Linux / macOS 使用目录遍历。

## 🧱 技术栈

| 层面 | 实现 |
|---|---|
| 宿主界面 | C++20 + Qt 6（Core / Gui / Widgets / Network），Windows / Linux / macOS 共用一套源码 |
| 索引与查询引擎 | 独立 C++20 引擎 `xunjieso`，Windows NTFS MFT + USN 增量同步，Linux / macOS 目录遍历 |
| 搜索语言 | 通配符（含拼音）、PCRE2 正则、PostgreSQL 风格只读 SQL、内置 Lua 5.4 脚本引擎 |
| 自然语言 | 本地规则中文拆句器 `@一句话:`，输出可编辑的条件胶囊，不上传用户输入与文件内容 |
| 扩展体系 | 宿主插件 SDK（原生动态库）+ Lua 图表脚本（自绘 / 事件 / 搜索重入）+ MCP 服务 |
| 交付形态 | Windows x64、Linux x64、macOS x64 预编译包；GitHub Actions CI；插件商城在线安装与更新 |

## 📥 下载

到 [Releases](https://github.com/Winlpl/SnailQuickSearch/releases/latest) 下载对应平台的压缩包，解压即用，**全部功能免费使用**：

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
| `assets/` | README 截图、演示 GIF 与项目封面 |

## 💬 参与讨论

- 有问题、想法或使用反馈：欢迎到 [Discussions](https://github.com/Winlpl/SnailQuickSearch/discussions) 交流（Announcements、General、Ideas、Q&A、Show and tell、Polls）。
- 遇到可复现的 Bug：请到 [Issues](https://github.com/Winlpl/SnailQuickSearch/issues) 提交，并附上系统版本与复现步骤。
- 想参与改进：请先阅读 [CONTRIBUTING.md](CONTRIBUTING.md)，参与社区即表示同意遵守 [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)。
- 更多帮助入口见 [SUPPORT.md](SUPPORT.md)；安全漏洞请按 [SECURITY.md](SECURITY.md) 私密报告，不要公开提交 Issue。

## 许可证

本项目自有代码采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)（基于 MIT 的源代码可用许可，非 OSI 开源许可证）。所有功能均可免费使用，无广告、无内购。第三方组件遵循各自许可证，详见 `third_party/` 内的许可文件。