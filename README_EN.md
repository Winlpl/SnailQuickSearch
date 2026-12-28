<div align="center">

<img src="assets/social-preview.png" alt="SnailQuickSearch — instant local file search for Windows, Linux, and macOS" width="100%">

# SnailQuickSearch

**Turn your hard drive into an instant local search engine.**

One shared codebase for Windows / Linux / macOS · search-as-you-type · full-disk indexing · Chinese natural-language conditions · grouping & charts · programmable plugin system

**Free to use · No ads · No in-app purchases · Every feature included · Local-first**

[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-2f81f7)](#-download)
[![C++](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](#build)
[![Qt](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)](#build)
[![Free](https://img.shields.io/badge/free-free%20to%20use-3fb950)](#-download)
[![License](https://img.shields.io/badge/license-MITNC--1.0-red)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Winlpl/SnailQuickSearch?color=3fb950)](https://github.com/Winlpl/SnailQuickSearch/releases/latest)
[![CI](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml/badge.svg)](https://github.com/Winlpl/SnailQuickSearch/actions/workflows/ci.yml)
[![Discussions](https://img.shields.io/badge/Discussions-Join-2f81f7?logo=github)](https://github.com/Winlpl/SnailQuickSearch/discussions)
[![Contributing](https://img.shields.io/badge/Contributing-welcome-3fb950)](CONTRIBUTING.md)

[**⬇ Download latest**](https://github.com/Winlpl/SnailQuickSearch/releases/latest) · [**🌐 Website**](https://www.xunjieso.com/) · [**📚 Articles & guides**](https://www.xunjieso.com/articles) · [**⚙ Search engine xunjieso**](https://github.com/Winlpl/xunjieso)

![SnailQuickSearch demo: natural-language conditions, grouping, image preview, and instant search](assets/demo.gif)

<sub>The demo uses a fictional sample folder; all files are sample data.</sub>

</div>

---

## ⚡ Why SnailQuickSearch

| What you care about | What SnailQuickSearch delivers |
|---|---|
| **Fast, with no waiting** | Search-as-you-type with no debounce delay; full-disk index stays in memory, so even millions of files scroll and return results instantly. |
| **Speaks plain language** | Type `@` and describe what you want in Chinese: `@一句话:` parses it on the spot into editable condition chips for time, type, size, path, content, attributes, grouping, statistics, and sorting. |
| **Searches deep** | Find by name, path, pinyin initials/full pinyin, extension, date, size, attributes, and **file contents** — with highlighted hit snippets, line numbers, and synchronized preview. |
| **Turns results into answers** | Grouped trees with pie charts, statistics columns, duplicate detection, folder sizes, interactive space maps, and programmable Lua charts turn search results into disk analysis reports. |
| **Extensible by design** | Bundles four plugins — Batch Rename, Lua Charts, File Type Stats, and the AI assistant (Windows, Linux, and macOS) — while more plugins (MCP server, Everything-compatible service, Disk Activity, Space Map, and more) install online from the plugin marketplace; you can also write your own Lua mini-apps. |
| **Stable, private, cross-platform** | Indexing, searching, and parsing all run locally with no internet dependency; one C++20 + Qt 6 codebase for Windows, Linux, and macOS with a fully custom-drawn UI, multi-window support, and six UI languages. |
| **Free, no strings attached** | Every feature is free to use, with no ads, no in-app purchases, and no license to buy; source is available under MIT + NO CLAUDE (MITNC-1.0). |

## ⚡ Benchmarks

> Measured in a standalone engine process without UI rendering. Test environment: AMD Ryzen 7 7700 (8 cores / 16 threads), 32 GB RAM, Windows 11; real index 168.32 MiB with 6,413,892 records. See [engine benchmarks](https://github.com/Winlpl/xunjieso#benchmarks) for the full breakdown and methodology.

| Metric | Measured |
|---|---:|
| First-time indexing (full drive D via NTFS MFT, administrator) | **5.81 s / 2,598,901 entries** (about 447k entries/s) |
| Index load | **0.82–1.08 s** |
| Resident memory (engine-reported / process private) | **409.90 MiB / 426.50 MiB** |
| Exact filename `README.md` | **19 ms** (6,517 hits) |
| Middle fuzzy `*报告*` | **8 ms** (183 hits) |
| Regex `\.exe$` | **27 ms** (25,920 hits) |
| Pinyin `baogao` / `bg` | **18 ms / 17 ms** |
| Full result `*` (6.41 million rows) | query **47 ms**; all IDs **3.3 ms**; all paths **2.31 s** |
| Incremental sync (USN new file) | **15–124 ms to DB / 14–234 ms searchable** |
| Idle CPU (16 logical CPUs, whole machine) | **about 0.02%–0.03%** |

## 🖼️ Gallery

| Grouped results + pie chart | Content search + hit snippets |
| :---: | :---: |
| ![Grouped results and pie chart](assets/screenshot-group.png) | ![Content search and hit snippets](assets/screenshot-content.png) |
| Group by extension, folder, date, size, or duplicates, with a live pie chart of the result set. | Search inside file contents: hit snippets are highlighted with line numbers while the preview jumps to the match. |

| Preview on selection | Space map (Lua Charts script) |
| :---: | :---: |
| ![Preview on selection](assets/screenshot-preview.png) | ![Space map](assets/screenshot-space-map.png) |
| Images, text, Markdown, PDF first pages, video first frames, audio covers — see inside without opening. Toggle with F4 and zoom in the lightbox. | A recursively nested treemap of folders and files; hover to highlight, click to drill down, and navigate with keyboard or mouse wheel. |

<div align="center">

![Plugin marketplace](assets/screenshot-market.png)

<sub>Plugin marketplace: browse, enable, configure, and install community plugins online.</sub>

</div>

## 🗣️ One sentence is enough

Treat the search box like a chat box: type `@` and describe what you need in plain language. The `@一句话:` tag parses Chinese natural-language input into ordinary condition chips (date / type / size / path / name / content / attributes / grouping / statistics / sorting). Every parsed condition stays visible, can be edited by hand, and its value can be changed from the `∨` menu.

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

## 🔍 Search capabilities

- **Search as you type** — results appear while typing, with no debounce delay; multiple windows, tray residency, and double-Ctrl global summon.
- **Five search modes** — Wildcard (keywords with built-in pinyin initials/full pinyin), Regex (PCRE2), SQL (PostgreSQL syntax, read-only SELECT), Lua filter, and Lua execute; custom modes can be saved.
- **Condition chips** — `@分类:`, `@文件名:`, `@扩展名:`, `@路径:`, `@修改时间:`, `@大小:`, `@属性:`, `@文件内容:`, `@排序:`, `@分组:`, and `@统计:` combine freely with normal keywords; chips can be appended, edited, and removed.
- **Content search** — `@文件内容:` searches inside plain text and Office documents (`docx` / `xlsx` / `pptx` plus legacy `doc` / `xls` / `ppt`), with highlighted snippets and line numbers; the preview pane follows the match without opening files one by one.
- **Instant preview** — the preview pane handles images, plain text, Markdown, the first page of PDFs, video first frames, audio tags and cover art, and file properties, with a lightbox view and quick toggle.
- **Search helpers** — search history and input cache, aliases and ratings, common places, quick filters, saved searches, category sidebar filters, multi-column sorting, virtual scrolling, and multi-select batch operations.

## 📊 Analysis capabilities

- **Grouping and statistics** — `@分组:` turns the list into an expandable group tree and draws a pie chart in the preview pane; `@统计:` turns "how many / how large in total" into a sortable column, aggregating by extension, folder, date, duplicate files (MD5), folder size, and more.
- **Space map** — a recursively nested treemap makes folder and file usage obvious, with hover-to-highlight correspondence, click to drill down, back navigation, copy path, and locate in folder.
- **Lua Charts / self-drawn search miniapp** — write your own Lua scripts under `plugins/lua-chart/data/scripts/` to aggregate the current result set and emit drawing commands (`draw.rect/line/polyline/circle/pie/text/input`) for full-area charts or interactive pages: the `☰` menu's "Chart View" submenu lists every available script, and clicking one writes an `@图表:script.lua` capsule into the search box and opens the full-area view.
  - Each window keeps one resident Lua state machine so globals persist across searches; `on_search(files, view, draw)` runs automatically after every search.
  - `on_event(ev, view, draw)` handles mouse enter/leave/click/right-click/wheel/double-click and custom input boxes, while `search.run(condition)` triggers a new search.
  - 13 built-in scripts: 地图空间, 时间线, 大小分布, 目录透视, 统计面板, 家庭媒体库, 极光驾驶舱, 琥珀编目, 琉璃画廊, 文件卡片, 文件表格, 搜索语法速查, API参考.
- **Disk Activity (install from the plugin marketplace)** — see which processes, folders, and files are reading/writing the disk in real time, trace "who read/wrote what", and get alerts for suspicious behavior.

## 🧩 Plugin system: 4 bundled plugins, more in the marketplace

Release packages bundle the following plugins out of the box:

| Category | Bundled plugins |
|---|---|
| **Search & productivity** | **Batch Rename** (rule-chain batch renaming with preview and undo) |
| **Analysis & visualization** | **Lua Charts** (programmable self-drawn charts and miniapps), **File Type Stats** (result counts by category, click to filter) |
| **Interface & info** | **AI assistant** (bundled on Windows, Linux, and macOS for natural-language file finding, reading, and organizing) |

- Everything else — **MCP server**, **Everything-compatible service**, **Disk Activity**, **Space Map**, **Media Preview**, Quick Filters, Saved Searches, Common Places, Sidebar Groups, SQL Generator, Volumes, and more — is available from the **plugin marketplace** for online install and update. Windows-only plugins (Disk Activity, Everything-compatible service) are offered for Windows only.
- Plugins use the public host plugin SDK to declare configuration, menus, sidebars, status bar items, preview panels, and multi-window capabilities, with hot reload.
- Nothing breaks without extra plugins: the app is fully usable out of the box.

## 🎨 Experience & integration

- **Multiple windows** — each search window has its own state, view, skin, language, and size; tray residency and global summon included.
- **Six UI languages** — Simplified Chinese, Traditional Chinese, English, Korean, Bahasa Melayu, and Thai.
- **Theme skins** — 18 built-in skins (default, dark, claude, cyber, ferrari, notion, glass, etc.) with per-window skin selection and live theme switching.
- **HiDPI and custom-drawn UI** — the whole interface is custom drawn with unified HiDPI scaling, typography, rounded corners, and motion; virtual scrolling keeps even millions of rows smooth.
- **System integration** — `snailsearch://` URL protocol, Explorer context menu entry, and launch at login.
- **Local-first** — indexing, search, and parsing all run locally with no internet dependency; the AI assistant is an optional plugin and network use is up to you.
- **Indexing on all three platforms** — indexing and queries are powered by the [xunjieso](https://github.com/Winlpl/xunjieso) engine: Windows uses NTFS MFT full-disk indexing with USN incremental sync, while Linux and macOS use directory traversal.

## 🧱 Technology stack

| Layer | Implementation |
|---|---|
| Host UI | C++20 + Qt 6 (Core / Gui / Widgets / Network), one shared codebase for Windows / Linux / macOS |
| Search engine | Standalone C++20 `xunjieso` engine; Windows NTFS MFT + USN incremental sync; directory traversal on Linux / macOS |
| Search languages | Wildcard (with pinyin), PCRE2 regex, PostgreSQL-style read-only SQL, embedded Lua 5.4 scripting |
| Natural language | Local rule-based Chinese parser for `@一句话:`, producing editable condition chips without uploading input or file contents |
| Extensibility | Host plugin SDK (native libraries) + Lua Charts scripts (drawing, events, search re-entry) + MCP server |
| Distribution | Prebuilt packages for Windows x64, Linux x64, and macOS x64; GitHub Actions CI; online plugin marketplace installs and updates |

## 📥 Download

Download the archive for your platform from [Releases](https://github.com/Winlpl/SnailQuickSearch/releases/latest) and run it directly — **every feature is free to use**:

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
| `assets/` | README screenshots, demo GIF, and project cover |

## 💬 Community

- Questions, ideas, and feedback: join [Discussions](https://github.com/Winlpl/SnailQuickSearch/discussions) (Announcements, General, Ideas, Q&A, Show and tell, Polls).
- Reproducible bugs: open an [Issue](https://github.com/Winlpl/SnailQuickSearch/issues) and include your OS version and steps to reproduce.
- Want to contribute: please read [CONTRIBUTING.md](CONTRIBUTING.md) first; participation means agreeing to follow the [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
- More help channels are listed in [SUPPORT.md](SUPPORT.md). For security issues, report privately as described in [SECURITY.md](SECURITY.md) instead of opening a public issue.

## License

This project's own code is licensed under the [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE) — an MIT-style source-available license, not an OSI-approved open-source license. Every feature is free to use, with no ads and no in-app purchases. Third-party components remain under their respective licenses; see the license files under `third_party/`.