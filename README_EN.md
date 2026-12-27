<div align="center">

# SnailQuickSearch

**Instant local file search for Windows, Linux, and macOS** — one shared codebase, search-as-you-type, full-disk indexing, and a built-in programmable plugin system.

[简体中文](README.md) | **English**

[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-2f81f7)](#-download)
[![C++](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](#build)
[![Qt](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)](#build)
[![License](https://img.shields.io/badge/license-MITNC--1.0-red)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Winlpl/SnailQuickSearch?color=3fb950)](https://github.com/Winlpl/SnailQuickSearch/releases/latest)
[![CI](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml/badge.svg)](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml)
[![Discussions](https://img.shields.io/badge/Discussions-Join-2f81f7?logo=github)](https://github.com/Winlpl/SnailQuickSearch/discussions)
[![Contributing](https://img.shields.io/badge/Contributing-welcome-3fb950)](CONTRIBUTING.md)

[**⬇ Download latest**](https://github.com/Winlpl/SnailQuickSearch/releases/latest) · [Website](https://www.xunjieso.com/) · [Search engine xunjieso](https://github.com/Winlpl/xunjieso)

![SnailQuickSearch demo: grouped results, image preview, and sorting by size](assets/demo.gif)

<sub>The demo uses a fictional `D:\SnailDemo` folder; all files are sample data.</sub>

</div>

---

## 🗣️ One sentence is enough

Type `@` and describe what you need in plain language. The `@一句话:` tag parses Chinese natural-language input into ordinary condition chips (date / type / size / path / name / content / attributes / grouping / statistics / sorting). Every parsed condition stays visible, can be edited by hand, and its value can be changed from the `∨` menu.

| What you want | Example input |
|---|---|
| Find by name or location | `桌面的扫描件` (scans on the desktop) · `D盘里的视频` (videos on drive D) · `除C盘外` (everything except drive C) |
| **Search inside file contents** | `里面写着TODO的文件` (files containing TODO) · `提到预算的文件` (files mentioning "budget") · `内容不含水印` (content without a watermark) |
| Find by date | `我老婆昨晚下载的` (downloaded last night) · `三年没动过的文件` (untouched for three years) · `国庆那七天` (the seven days of National Day) · `入秋以后` (since autumn began) |
| Find by size or format | `几十兆的视频` (videos tens of MB in size) · `一个半G以上` (1.5 GB or larger) · `空文件` (empty files) · `4K的电影` (4K movies) · `图片以外的其他都要` (everything except images) |
| **Group / find duplicates** | `每种格式有多少个` (how many of each format) · `重复文件,至少3份` (duplicate files with at least 3 copies) · `按月份分组` (group by month) · `哪些目录最占地方` (which folders take the most space) |
| **Count and sum** | `每个文件夹里有多少个图片` (how many images are in each folder) · `统计视频总大小` (total size of videos) |
| Sort | `按大小排序` (sort by size) · `以修改时间倒序` (newest modified first) · `按扩展名排序` (sort by extension) · `从旧到新` (oldest first) |
| Manual fallback | Type `@` to see every condition type (keep typing to filter, `↑↓` to choose, `Enter` to accept); you can also write `@SQL:SELECT …` or switch between five search modes |

> `@一句话` is a local rule-based parser, not a large language model: your input, file names, and file contents never leave your machine. Unrecognized text is highlighted in red with an explanation instead of being guessed.

## 🖼️ Gallery

| Grouped results with a pie chart | Image preview |
| :---: | :---: |
| ![Grouped results](assets/screenshot-group.png) | ![Image preview](assets/screenshot-preview.png) |

## ✨ Features

- **Search as you type** — results appear while typing, with no debounce delay; supports multiple windows and a tray icon.
- **Five search modes** — Wildcard (keywords with built-in pinyin initials/full pinyin), Regex (PCRE2), SQL (PostgreSQL syntax, read-only SELECT), Lua filter, and Lua execute; custom modes can be saved.
- **`@一句话` and condition chips** — Chinese natural-language parsing plus condition chips such as `@文件名:`, `@修改时间:`, `@路径:`, `@分组:`, and `@统计:` that combine freely with normal keywords, can be edited, and accept new values.
- **Grouping and statistics** — `@分组:` turns the list into an expandable group tree and draws a pie chart in the preview pane; `@统计:` turns "how many / how large in total" into a sortable column.
- **Result preview** — the preview pane handles images, plain text, Markdown, the first page of PDF files, video first frames, audio tags and cover art, plus a lightbox view.
- **Plugin system** — bundled plugins include an AI assistant, an MCP server, an Everything-compatible service, media preview, batch rename, a disk space map, quick filters, saved searches, a SQL generator, type statistics, volume information, common locations, sidebar groups, and Lua Charts.
- **Lua Charts / self-drawn search miniapp** — write your own Lua scripts under `plugins/lua-chart/data/scripts/` to aggregate the current result set and emit drawing commands (`draw.rect/line/polyline/circle/pie/text/input`) for full-area charts or interactive miniapp pages: the ☰ menu's "Chart View" submenu lists every available script, and clicking one writes an `@图表:script.lua` capsule into the search box and opens the full-area view (you can also pick from the `@` candidates or the capsule dropdown, or type `@图表:` plus the filename manually). Each window keeps one resident Lua state machine so globals persist across searches; `on_search(files, view, draw)` runs automatically after every search. Scripts can also handle mouse enter/leave/click/right-click/wheel/double-click and host-backed input boxes via `on_event(ev, view, draw)`, and trigger new searches with `search.run(condition)` (built-in demos: 大小分布.lua, 时间线.lua, API参考.lua, etc.; full-page themes: 极光驾驶舱.lua, 琥珀编目.lua, 琉璃画廊.lua, 家庭媒体库.lua — pick one from the Chart View menu to replace the default page).
- **Six UI languages** — Simplified Chinese, Traditional Chinese, English, Korean, Bahasa Melayu, and Thai.
- **Local-first** — indexing, search, and sentence parsing all run locally with no internet dependency; the AI assistant is an optional plugin and is not required for any search feature.
- **System integration** — supports the `snailsearch://` URL protocol, an Explorer context menu entry, and launch at login.
- **Indexing on all three platforms** — indexing and queries are powered by the [xunjieso](https://github.com/Winlpl/xunjieso) engine; Windows uses NTFS MFT full-disk indexing with USN incremental sync, while Linux and macOS use directory traversal.

## 📥 Download

Download the archive for your platform from [Releases](https://github.com/Winlpl/SnailQuickSearch/releases/latest) and run it directly:

| Platform | Archive | Launch |
|---|---|---|
| Windows 10/11 x64 | `SnailQuickSearch-<version>-windows-x64.zip` | Extract and run `snailqt.exe` |
| Linux x64 | `SnailQuickSearch-<version>-linux-x64.tar.gz` | Extract and run `snailqt.sh` |
| macOS x64 | `SnailQuickSearch-<version>-macos-x64.zip` | Extract and open `snailqt.app` |

> Requirements: the Windows archive bundles the required VC++ runtime, so nothing else needs to be installed. The Linux archive targets 64-bit desktop distributions comparable to or newer than Ubuntu 22.04 / Debian 12 / Fedora 36 (glibc ≥ 2.34); Qt and common runtime libraries are bundled. The macOS archive is Intel x64 (runs on Apple Silicon via Rosetta 2) and requires macOS 11+. The app is ad-hoc signed; if macOS warns that the developer cannot be verified on first launch, right-click `snailqt.app` and choose Open, or run `xattr -dr com.apple.quarantine snailqt.app`.
>
> Full-disk indexing on Windows requires administrator privileges. With standard privileges, add the folders or drives you want to index in Settings → Index.

## Build

Requirements: CMake 3.24+, a C++20 compiler, and Qt 6.5+ with the Core, Gui, Widgets, and Network modules.

The search engine lives next to this repository in `../xunjieso`, or you can point to it with `-DXJS_ENGINE_DIR=<engine directory>`.
Runtime artifacts are written to `../输出/<platform>/` by default and can be changed with `-DXJS_OUTPUT_DIR=<directory>`.

### Windows

```powershell
$env:QT_ROOT = 'C:\Qt\6.8.3\msvc2022_64'
cmake --preset windows-x64
cmake --build build/windows-x64 --config Release --target snailqt --parallel 8
```

Or configure explicitly:

```powershell
cmake -S . -B build/windows-x64 -G "Visual Studio 17 2022" -A x64 `
      -DCMAKE_PREFIX_PATH=<Qt6 directory>
cmake --build build/windows-x64 --config Release --target snailqt --parallel 8
```

To package the runtime, deploy the Qt libraries and platform plugins with `windeployqt`.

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

## Repository layout

| Directory | Contents |
|---|---|
| `应用/` | Application services and startup flow |
| `核心/` | Configuration, natural-language parser, and core data structures |
| `界面/` | Main window and UI components |
| `绘图/` | Skins and drawing |
| `平台/` | Platform host adapters and engine bridge |
| `插件/` | Runtime plugins built from this repository |
| `资源/` | Icons and seed resources (skins, language packs, default configuration) |
| `测试/` | Core regression and deployment checks |
| `third_party/` | Third-party components and license files |
| `assets/` | README demo media and project cover |

## 💬 Community

- Questions, ideas, and feedback: join [Discussions](https://github.com/Winlpl/SnailQuickSearch/discussions) (Announcements, General, Ideas, Q&A, Show and tell, Polls).
- Reproducible bugs: open an [Issue](https://github.com/Winlpl/SnailQuickSearch/issues) and include your OS version and steps to reproduce.
- Want to contribute: please read [CONTRIBUTING.md](CONTRIBUTING.md) first; participation means agreeing to follow the [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
- More help channels are listed in [SUPPORT.md](SUPPORT.md). For security issues, report privately as described in [SECURITY.md](SECURITY.md) instead of opening a public issue.

## License

This project's own code is licensed under the [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE) — an MIT-style source-available license, not an OSI-approved open-source license. Third-party components remain under their respective licenses; see the license files under `third_party/`.