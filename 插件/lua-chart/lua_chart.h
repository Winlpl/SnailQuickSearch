#pragma once
/*
 * lua_chart.h — 「Lua 图表」插件内部契约（lua_chart.cpp ↔ lua_vm.cpp）
 *
 * 职责切分：
 *   lua_chart.cpp  插件导出面 / 窗口几何查询 / 单 worker 线程 / 每窗常驻 VM /
 *                  已发布指令缓存 / list.paint 回放
 *   lua_vm.cpp     单状态机 Lua 沙箱 / files·view·draw 绑定 / 指令收集 / 限额
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include "../../核心/xjs_plugin_sdk.h"

struct xjs_result;
struct xjs_engine;

namespace lc {

enum class CmdKind : uint8_t { Rect, Line, Polyline, Circle, Pie, Text, Input, Control, ClipPush, ClipPop, Icon };

/* 颜色：语义色 (宿主皮肤槽位) 或字面 0xAARRGGBB（换肤时语义色随皮肤刷新，不重跑脚本） */
struct CmdColor {
    bool semantic = true;
    uint8_t slot = 0;
    uint32_t argb = 0xFF000000u;
};

struct CmdStyle {
    CmdColor color;
    float alpha = 1.0f;
    float width = 1.0f;
    float radius = 0.0f;
    bool fill = true;
    bool closed = false;    /* polyline: style.closed=true 闭合首尾点（透传 ops->Polyline closed） */
    uint8_t fontSlot = 1;   /* 0 tiny / 1 dim / 2 row */
    uint8_t align = 0;      /* 0 left / 1 center / 2 right */
    std::vector<std::string> highlight;  /* Text: 命中关键词（宿主按 hl 色单趟高亮，空 = 普通文本） */
};

struct Cmd {
    CmdKind kind = CmdKind::Rect;
    float a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;   /* 几何参数（DIP，见各函数） */
    std::vector<float> pts;                          /* polyline: x0,y0,x1,y1,... */
    std::string text;                                /* 文字 / Input/Control: id */
    std::string value;                               /* Input/Control: value 文本 */
    bool valueSet = false;                           /* Input/Control: 脚本显式传了 value (含空串); 未传 = 不覆盖控件 */
    std::string placeholder;                         /* Input: 占位文本 */
    std::string label;                               /* Control: 文本标签 */
    std::string options;                             /* Control: 选项 JSON */
    int ctrl = 0;                                    /* Control: XJS_CONTROL_* */
    int iconFileId = -1;                             /* Icon: 引擎文件 ID */
    int flags = 0;                                   /* Input/Control: bit0 只读 / bit1 无边框 / bit2 禁用 / bit3 可输入 / bit4 横排 */
    CmdStyle style;
};

/* 一轮统计产出的完整绘制数据（不可变快照；worker 写 -> UI 绘制读）。 */
struct ChartData {
    float blockW = 0, blockH = 0;   /* 生成时整块画布 DIP 尺寸（未声明内容高时回放按当前 Bounds 等比缩放） */
    float rowW = 0, rowH = 0;       /* 生成时行画布 DIP 尺寸 */
    double contentH = 0;            /* draw.content/draw.viewport 声明的内容总高 DIP（>0 = 整页模式: 不缩放, 超视口由宿主出滚动条） */
    double genScrollY = 0;          /* 生成快照时的 geom.scrollY（UI 用它把旧快照临时对齐到当前滚动位置防跳位） */
    bool viewport = false;          /* 视口虚拟长页 (draw.viewport): 宿主不预平移, 指令坐标已按视口本地绘制 */
    std::vector<Cmd> block;
    std::vector<Cmd> overlay;                         /* draw.fixed() 之后的固定层（视口本地坐标，不随滚动预平移） */
    std::vector<Cmd> header;                          /* draw.header.* 顶部表头带指令 (坐标 1:1 DIP) */
    std::vector<Cmd> preview;                         /* draw.preview.* 预览面板内容区指令 (坐标 1:1 DIP) */
    std::vector<Cmd> sidebar;                         /* draw.sidebar.* 侧栏内容区指令 (坐标 1:1 DIP) */
    std::unordered_map<int, std::vector<Cmd>> rows;   /* fileId → 行指令 */
    std::string error;                                 /* 非空 = 脚本错误/超时 */
};

struct Geometry {
    float viewW = 0, viewH = 0;     /* 整块画布 (列表行区) */
    float rowW = 0, rowH = 0;       /* 行画布 */
    float headW = 0, headH = 0;     /* 顶部表头带 (整块图表视图下供 draw.header); 宽同列表宽 */
    double scrollY = 0;             /* 整块自绘页当前滚动偏移 (DIP; 对应 Lua view.scrollY; double 支持百万行内容) */
    /* 预览面板内容区 / 侧栏: 供 view.previewOpen/previewWidth/previewHeight、
       view.sidebarOpen/sidebarWidth/sidebarHeight 与 draw.preview / draw.sidebar 排版 */
    bool previewOpen = false;
    float previewW = 0, previewH = 0;
    bool sidebarOpen = false;
    float sidebarW = 0, sidebarH = 0;
    /* 当前窗口皮肤色板（与宿主 GetSkinJsonOf 同名同源；每轮脚本注入全局 theme 表） */
    std::vector<std::pair<std::string, std::string>> themeColors;
    bool skinDark = false;          /* 按 bg1 明度判断的深色皮肤标记（theme.dark） */
};

/* ui.after(ms, id) 的本轮请求：worker 在脚本运行结束后转成定时事件 (type="timer", id=原样回传) */
struct AfterRequest {
    int ms = 0;
    std::string id;
};

/* 每窗口常驻 Lua 状态机（只归 worker 线程所有） */
struct WinVm {
    lua_State* L = nullptr;
    void* luamem = nullptr;         /* LuaMem*（自定义分配器计数） */
    uint64_t token = 0;             /* 所属窗口令牌 (search.run 等回调要用) */
    std::string scriptName;
    std::string source;             /* 脚本源码（一次性脚本每轮重跑顶层要用） */
    uint64_t scriptStamp = 0;
    /* 脚本用户设置：JSON 对象（键 → 原生 bool/number/string），每轮执行前压入全局 config / 同名全局变量 */
    std::string configJson;
    std::vector<std::string> injectedGlobals;   /* 上一轮注入过的同名全局名（重新注入前清掉旧值） */
    /* 数据变更游标（宿主 data.version / data.changesSince）：初始 on_search 完成后记当前版本，
       收到 data 事件时按游标拉增量；epoch 变化/日志溢出由宿主返回 full=true 让脚本整体重建。 */
    long long dataEpoch = 0;
    long long dataRevision = 0;
    bool dataCursorValid = false;          /* 上面游标是否来自有效 data.version（旧宿主可能没有） */
    /* files.watch 声明的数据订阅域（本轮 on_search 重置为默认全部；脚本可缩小到目录根） */
    bool watchDirty = false;               /* 本轮脚本调用过 files.watch（或 on_search 默认域需要上报） */
    bool watchAll = true;
    std::vector<std::string> watchRoots;
    unsigned long long watchGen = 0;       /* 所属图表页代际：防新一轮搜索/退出后旧 job 迟到登记订阅 */
    bool hasOnSearch = false;
    bool hasOnEvent = false;
    std::vector<AfterRequest> afterReqs;   /* 本轮 ui.after 排队（每次运行开始清空，worker 读取后转定时事件） */

    /* 本次运行上下文（VmRun 开始时装，结束清） */
    xjs_result* result = nullptr;
    xjs_engine* eng = nullptr;
    int count = 0;
    bool fullResult = false;        /* 上一次 on_search 时结果是否覆盖整个索引（不随同步中 live 计数漂移） */
    std::vector<Cmd>* block = nullptr;
    std::vector<Cmd>* overlay = nullptr;  /* draw.fixed() 目标（固定层，盖在滚动内容之上） */
    std::vector<Cmd>* header = nullptr;   /* draw.header.* 目标; nullptr = 不在绘制上下文中 */
    std::vector<Cmd>* preview = nullptr;  /* draw.preview.* 目标 (预览面板内容区) */
    std::vector<Cmd>* sidebar = nullptr;  /* draw.sidebar.* 目标 (侧栏内容区) */
    std::unordered_map<int, std::vector<Cmd>>* rows = nullptr;
    int cmdTotal = 0;
    int clipDepth = 0;              /* 本轮 draw.clip 未配对 draw.unclip 的层数（结束自动补齐防污染宿主画布） */
    double contentH = 0;            /* draw.content/draw.viewport 声明的内容总高 (持久保留: 未重新声明沿用上值, 传 0 切回缩放) */
    bool viewport = false;          /* 是否视口虚拟长页 (draw.viewport 设置, draw.content 清除) */
    bool fixedLayer = false;        /* draw.fixed() 后为 true：后续整块指令进入固定层 */
    bool inEvent = false;           /* 当前处于 on_event 调用中 (files.menu 缺省坐标取 ev.x/ev.y) */
    float evX = 0, evY = 0;         /* 本次 on_event 的画布坐标 */
    std::chrono::steady_clock::time_point deadline;
    const std::atomic<bool>* cancel = nullptr;
    /* 原生批量扫描 (files.batch) 进度上报: 本轮起始时刻 + 上次上报时刻 + 已扫最大行数 + 标题 */
    std::chrono::steady_clock::time_point jobStart;
    std::chrono::steady_clock::time_point lastProgress;
    long long progressDone = 0;
    std::string progressLabel;       /* files.progress(label) 设置, 空 = 默认标题 */
    bool progressLoading = false;    /* 正在执行脚本顶层加载 (尚无 result/count 也可上报等待进度) */
};

/* 限额（超限抛 Lua 错误，不静默丢） */
inline constexpr int kMaxCmdTotal = 200000;
inline constexpr int kMaxRowFiles = 50000;
inline constexpr int kMaxPolyPoints = 4096;
inline constexpr int kMaxTextBytes = 1024;
inline constexpr size_t kMaxMemBytes = 128ull * 1024 * 1024;

/* 交互事件 (宿主 list.paint.input 归一化后喂给脚本 on_event) */
struct EventInput {
    int kind = 0;
    int scope = 0;
    int rowIndex = -1;
    int rowFileId = -1;
    float x = 0, y = 0;
    int button = 0;
    int wheelDelta = 0;
    int mods = 0;
    double scrollY = 0;             /* BLOCK 自绘页当前滚动偏移 (SCROLL 事件 = 滚动后新偏移) */
    double contentH = 0;            /* BLOCK 自绘页内容总高 */
    int index = -1;                 /* CHANGE: select/radio 选项下标 */
    int checked = -1;               /* CHANGE: checkbox/toggle/radio 是否选中 (0/1) */
    bool skinEvent = false;          /* 皮肤变化触发的重绘（ev.type="skin"；走缓存不重扫） */
    bool timerEvent = false;         /* ui.after 到点触发的定时事件（ev.type="timer"；ev.id=tag） */
    bool dataEvent = false;          /* 宿主数据变化 settle 后的动态刷新事件（ev.type="data"） */
    std::string dataJson;            /* data 事件：宿主 data.changesSince 返回的 UTF-8 JSON 快照 */
    std::string inputId;
    std::string value;
};

/* 探测脚本顶层声明的全局 settings 表，返回规范化 JSON 数组（无声明/运行失败返回 "[]"）。
   独立临时状态机 + 短超时，不触碰脚本正式 VM，不保留任何状态。 */
std::string ProbeSettingsSchema(const std::string& source);

bool VmCreate(WinVm* vm, const Geometry& geom, const std::string& source, const std::string& chunkName,
              std::string* err, int timeoutMs, const std::atomic<bool>* cancel);
void VmClose(WinVm* vm);
/* 执行一轮统计：成功返回 true（指令写入 out.block/rows）；失败 out.error 带原因。 */
bool VmRun(WinVm* vm, xjs_result* result, const Geometry& geom, int timeoutMs,
           const std::atomic<bool>* cancel, ChartData* out);
/* 执行一轮交互回调 on_event(ev, view, draw)：脚本没定义 on_event 时直接返回 true (不产指令)。 */
bool VmRunEvent(WinVm* vm, xjs_result* result, const Geometry& geom, int timeoutMs,
                const std::atomic<bool>* cancel, const EventInput& ev, ChartData* out);
/* search.run / search.set 的宿主实现注入（由 lua_chart.cpp 提供, 内部 ui.post 回 UI 线程调 chainSet） */
using SearchRunner = bool (*)(void* user, uint64_t token, const std::string& chain,
                              bool execute, std::string* err);
void SetSearchRunner(SearchRunner fn, void* user);
/* files.select(idOrIds[, op]) 的宿主实现注入（由 lua_chart.cpp 提供, 内部 ui.post 回 UI 线程调 window.select:
   与鼠标点选列表行同一落点 -> 写引擎选中集 / 刷新预览面板 / 整窗重绘; idsJson 为整数数组 JSON） */
using SelectRunner = bool (*)(void* user, uint64_t token, const std::string& idsJson,
                              const std::string& op, std::string* err);
void SetSelectRunner(SelectRunner fn, void* user);
/* files.open(fileId[, reveal])：宿主 OpenFile 打开/定位（和原生双击/回车、底部「定位文件」同一路）。 */
using OpenRunner = bool (*)(void* user, uint64_t token, int fileId, bool reveal, std::string* err);
void SetOpenRunner(OpenRunner fn, void* user);
/* files.menu(fileId[, x, y])：宿主 window.fileMenu 弹原生/自绘右键菜单（x/y = 画布坐标）。 */
using FileMenuRunner = bool (*)(void* user, uint64_t token, int fileId, float x, float y,
                                std::string* err);
void SetFileMenuRunner(FileMenuRunner fn, void* user);
/* files.tree()：宿主 public API result.dirTree 的脚本包装（与所有原生插件同一入口/同一实现）。
   req 已填好 result/engine/total/progress；回包 JSON 文本；返回 false 时 err 带原因。 */
using DirTreeRunner = bool (*)(void* user, const XjsDirTreeReq* req, std::string* jsonOut,
                              std::string* err);
void SetDirTreeRunner(DirTreeRunner fn, void* user);
/* files.dirChildren(folder[, offset, limit])：宿主 public API result.dirChildren 的脚本包装，
   展开目录树里折叠的 "其余"；与所有原生插件同一入口/同一实现。 */
using DirChildrenRunner = bool (*)(void* user, const XjsDirChildrenReq* req, std::string* jsonOut,
                                   std::string* err);
void SetDirChildrenRunner(DirChildrenRunner fn, void* user);
/* files.selected([maxIds]) / files.selectedSet([maxIds])：读宿主当前选中文件 ID（高亮与原生选中同步）。 */
using SelectedRunner = bool (*)(void* user, uint64_t token, int maxIds, std::vector<int>* ids,
                                std::string* err);
void SetSelectedRunner(SelectedRunner fn, void* user);
/* 通用脚本运行进度上报注入（由 lua_chart.cpp 提供）: 任意脚本运行超过 ~120ms 后按节流回调,
   插件在自绘画布上画进度占位并 Repaint; done/total = 结果集行数, elapsedMs = 已运行毫秒。
   不要求脚本做任何配合，files.progress(label) 只用来覆盖默认标题。 */
using ProgressRunner = void (*)(void* user, uint64_t token, const std::string& label,
                                long long done, long long total, long long elapsedMs);
void SetProgressRunner(ProgressRunner fn, void* user);
/* 宿主公共 API data.version / data.changesSince 的脚本包装（所有插件/脚本同一能力）：
   files.version() → {epoch, revision}; files.changesSince(epoch, revision[, max]) → 同宿主 JSON 表。 */
using DataVersionRunner = bool (*)(void* user, long long* epoch, long long* revision, std::string* err);
void SetDataVersionRunner(DataVersionRunner fn, void* user);
using DataChangesRunner = bool (*)(void* user, long long epoch, long long revision, int limit,
                                   std::string* jsonOut, std::string* err);
void SetDataChangesRunner(DataChangesRunner fn, void* user);
/* search.folders(pathsJson)：把一组目录并入链上的 @路径: 胶囊并整链重搜
   （宿主 hosted.folders 公共入口，与原生右键“搜索此文件夹”同一条路）。 */
using FoldersRunner = bool (*)(void* user, uint64_t token, const std::string& pathsJson,
                               std::string* err);
void SetFoldersRunner(FoldersRunner fn, void* user);
/* ui.copyText(text)：写文本剪贴板（宿主 ClipboardSetText 公共表，所有插件共用）。 */
using CopyTextRunner = bool (*)(void* user, const std::string& text, std::string* err);
void SetCopyTextRunner(CopyTextRunner fn, void* user);
/* ui.revealPath(path)：在系统文件管理器里定位任意路径（宿主 url.run reveal= 同一实现）。 */
using RevealPathRunner = bool (*)(void* user, uint64_t token, const std::string& path,
                                  std::string* err);
void SetRevealPathRunner(RevealPathRunner fn, void* user);

} // namespace lc
